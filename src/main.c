/*
 * CPC Plus / GX4000 hardware scrolling demo
 * Stage 5: independently configurable horizontal and vertical scroll speeds.
 */

#include <cpctelera.h>

#define SCREEN_BYTES 64u

// #define SCREEN_HEIGHT 192u
#define SCREEN_HEIGHT 248u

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
				u8 pen = local_y == 1
						 ? 15u
						 : grid_pen((world_char &
								    0x7FFFu) >>
								    1,
							   cell_y);

				solid = cpct_px2byteM0(pen, pen);
				edge = cpct_px2byteM0(0, pen);
			}
		}

		u8 *dst = (u8 *)(bank | slot);

		dst[0] = (world_char & 1u) ? solid : edge;
		dst[1] = solid;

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

/* Commit BOTH axes together so scrolling one axis preserves the other. */
static void apply_scroll(void) {
	u16 start = CRTC_BASE | ring_slot(g_world_char, g_world_y);
	u8 sscr = (u8)(ASIC_SCROLL_HIDE_BORDER | ((g_world_y & 7u) << 4) |
		       (g_delay << 2));

	cpct_setCRTCReg(12, (u8)(start >> 8));
	cpct_setCRTCReg(13, (u8)start);

	cpct_asicPageConnect();
	*ASIC_SSCR_ADRESS = sscr;
	cpct_asicPageDisconnect();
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
			draw_column(
				(u16)(next_char + SCREEN_CHARS - 1u), next_y);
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

	// cpct_setCRTCReg(6, SCREEN_ROWS);
	cpct_setCRTCReg(6, SCREEN_ROWS); // 31 character rows
	cpct_setCRTCReg(7, 33);		 // Re-centre vertically

	cpct_setCRTCReg(9, 7);	   /* Eight scanlines per character row. */
	cpct_setCRTCReg(12, 0x30); /* Video RAM at 0xC000. */
	cpct_setCRTCReg(13, 0x00);

	cpct_asicUnlock();
	cpct_asicPageConnect();

	/* Mask the first character throughout scrolling. */
	*ASIC_SSCR_ADRESS = ASIC_SCROLL_HIDE_BORDER;

	/* Keep the display black while the initial grid is constructed. */
	for (pen = 0; pen < 16; ++pen)
		cpct_asicSetPalColour(pen, 0);
	cpct_asicSetBorder(0);

	cpct_asicPageDisconnect();

	/* Clear all 16 KB, including the presently undisplayed buffer space. */
	cpct_memset((void *)VIDEO_BASE, 0, 0x4000);
}

void main(void) {
	initialise();
	draw_grid();

	cpct_waitVSYNCStart();
	cpct_asicPageConnect();
	cpct_asicSetPalette(g_palette, 16);
	cpct_asicPageDisconnect();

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
