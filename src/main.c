/*
 * CPC Plus / GX4000 hardware scrolling demo
 * Stage 2: continuous horizontal hardware scrolling.
 */

#include <cpctelera.h>

#define SCREEN_BYTES    64u
#define SCREEN_HEIGHT   192u
#define SCREEN_CHARS    (SCREEN_BYTES / 2u)
#define SCREEN_ROWS     (SCREEN_HEIGHT / 8u)

/* Mode 0: two pixels per byte, eight pixels by sixteen scanlines per cell. */
#define CELL_BYTES      4u
#define CELL_HEIGHT     16u

#define VIDEO_BASE      0xC000u
#define CRTC_BASE       0x3000u
#define CRTC_RING_MASK  0x03FFu

/* World position in CRTC characters, independent of the VRAM offset. */
static u16 g_world_char = 0;
static u8 g_delay = 0;

/* Pen 0 is the outline, pens 1-14 are shades and pen 15 is the highlight. */
static const u16 g_palette[16] = {
    cpctm_asicColor(0,  0,  0),
    cpctm_asicColor(2,  4,  4),
    cpctm_asicColor(2,  5,  5),
    cpctm_asicColor(3,  5,  5),
    cpctm_asicColor(3,  6,  6),
    cpctm_asicColor(4,  6,  6),
    cpctm_asicColor(4,  7,  7),
    cpctm_asicColor(5,  7,  7),
    cpctm_asicColor(5,  8,  8),
    cpctm_asicColor(6,  8,  8),
    cpctm_asicColor(6,  9,  9),
    cpctm_asicColor(7,  9,  9),
    cpctm_asicColor(7, 10, 10),
    cpctm_asicColor(8, 10, 10),
    cpctm_asicColor(8, 11, 11),
    cpctm_asicColor(9, 12, 12)
};

/* Return a stable shade for a world cell, without storing a tilemap. */
static u8 grid_pen(u16 cell_x, u16 cell_y)
{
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
static u8 grid_byte(u16 x, u16 y)
{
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
static u8 *screen_line(u8 y)
{
    u16 offset = ((u16)(y & 7u) << 11)
               + ((u16)(y >> 3) << 6);

    return (u8 *)(VIDEO_BASE + offset);
}

static void draw_grid(void)
{
    u8 y;
    u8 x;

    for (y = 0; y < SCREEN_HEIGHT; ++y) {
        u8 *dst = screen_line(y);

        for (x = 0; x < SCREEN_BYTES; ++x)
            *dst++ = grid_byte(x, y);
    }
}

/* Draw one four-pixel-wide CRTC character column into the circular buffer.
 * One character occupies two bytes on each of the eight raster banks.
 */
static void draw_column(u16 world_char)
{
    u16 world_x = (u16)(world_char << 1);
    u16 slot = world_char & CRTC_RING_MASK;
    u8 row;
    u8 hi0 = grid_byte(world_x, 1u);
    u8 hi1 = grid_byte((u16)(world_x + 1u), 1u);

    for (row = 0; row < SCREEN_ROWS; ++row) {
        u8 y = (u8)(row << 3);
        u8 b0 = grid_byte(world_x, (u16)(y + 2u));
        u8 b1 = grid_byte((u16)(world_x + 1u), (u16)(y + 2u));
        u16 addr = VIDEO_BASE + (slot << 1);
        u8 raster = 0;
        u8 *dst;

        /* The first two rasters of each sixteen-line cell are its edges. */
        if (!(row & 1u)) {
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

/* The CRTC scrolls in four-pixel steps; SSCR delays the image to the right
 * by 0-3 Mode 0 pixels. Together they provide signed one-pixel motion.
 */
static void scroll_horizontal(i8 direction)
{
    u8 coarse_changed = 0;

    if (direction > 0) {
        if (g_delay == 0u) {
            ++g_world_char;
            g_delay = 3u;
            coarse_changed = 1;
        } else {
            --g_delay;
        }
    } else {
        if (g_delay == 3u) {
            --g_world_char;
            g_delay = 0u;
            coarse_changed = 1;
        } else {
            ++g_delay;
        }
    }

    /* Commit the display registers at VSYNC, before drawing the new edge. */
    if (coarse_changed) {
        u16 start = CRTC_BASE | (g_world_char & CRTC_RING_MASK);
        cpct_setCRTCReg(12, (u8)(start >> 8));
        cpct_setCRTCReg(13, (u8)start);
    }

    cpct_asicPageConnect();
    *ASIC_SSCR_ADRESS = (u8)(ASIC_SCROLL_HIDE_BORDER |
                             (g_delay << 2));
    cpct_asicPageDisconnect();

    /* Update only the column entering the new CRTC window. */
    if (coarse_changed) {
        if (direction > 0)
            draw_column((u16)(g_world_char + SCREEN_CHARS - 1u));
        else
            draw_column(g_world_char);
    }
}

static void initialise(void)
{
    u8 pen;

    cpct_disableFirmware();
    cpct_setVideoMode(0);

    /* Standard CPC timing, with a narrower and slightly shorter display. */
    cpct_waitVSYNCStart();
    cpct_setCRTCReg(1, SCREEN_CHARS);
    cpct_setCRTCReg(2, 42);       /* Re-centre the 32-character display. */
    cpct_setCRTCReg(6, SCREEN_ROWS);
    cpct_setCRTCReg(9, 7);        /* Eight scanlines per character row. */
    cpct_setCRTCReg(12, 0x30);    /* Video RAM at 0xC000. */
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

void main(void)
{
    initialise();
    draw_grid();

    cpct_waitVSYNCStart();
    cpct_asicPageConnect();
    cpct_asicSetPalette(g_palette, 16);
    cpct_asicPageDisconnect();

    while (1) {
        i8 direction = 0;

        cpct_scanKeyboard_f();

        if (cpct_isKeyPressed(Key_CursorRight))
            ++direction;
        if (cpct_isKeyPressed(Key_CursorLeft))
            --direction;

        cpct_waitVSYNCStart();

        if (direction)
            scroll_horizontal(direction);
    }
}
