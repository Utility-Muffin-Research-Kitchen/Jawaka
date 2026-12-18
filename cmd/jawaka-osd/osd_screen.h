#ifndef JW_OSD_SCREEN_H
#define JW_OSD_SCREEN_H

/* Leaf's full screens on xylem (OS=xylem): `jawaka-osd --screen NAME`.
 *
 * On stock, umrk-leaf-session shows its shutdown pauses as loong_transition
 * pictures. xylem has no loong_transition, so leaf-xylem-session starts one of
 * these per screen instead, and stops the last one when it starts the next.
 * Each draws the whole panel, in Leaf's font and language:
 *
 *   - into the framebuffer (/dev/fb0) first. Nothing shows from there while
 *     Weston has the display, but the kernel puts the framebuffer back on the
 *     panel the moment Weston is gone, as it is for the last part of every
 *     power-off. Without it the panel would show the boot screen again there;
 *   - then over Weston, while it runs, as a window the kiosk shell keeps on
 *     top ("Jawaka OSD", as the banners).
 *
 * The process serves no requests and stays until it is signalled. What it
 * drew into the framebuffer stays after it exits.
 *
 * osd_screen.c is the part with no display (the screens' text, how a line is
 * wrapped, how the picture is turned into the framebuffer's rows),
 * osd_screen_render.c draws the picture and osd_screen_main.c shows it. */

#include "cmd/jawaka-osd/osd_layout.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    const char *name;    /* as the session asks for it */
    const char *title;   /* English; translated where drawn */
    const char *body;    /* English, or NULL */
} jw_osd_screen;

/* `jawaka-osd --screen NAME`: the whole program. */
int jw_osd_screen_main(int argc, char *argv[]);

/* Draw the screen, title and body wrapped and centred as one block on black,
   into a w x h picture of 0xRRGGBB pixels, in the loaded language and the
   font the banners use (osd_text.h). -1, with the picture black, when there
   is no font. */
int jw_osd_screen_render(const jw_osd_screen *screen, uint32_t *picture, int w, int h);

/* The screen with this name, or NULL. */
const jw_osd_screen *jw_osd_screen_find(const char *name);
const jw_osd_screen *jw_osd_screen_at(size_t index);   /* NULL past the end */

/* Wrap `text` into at most `max_lines` lines that each measure within
   `max_w`: at spaces where it can, and between characters where a word (or
   a language written without spaces) is wider than a line. A line that
   still doesn't fit, or text past the last line, is shortened with "...".
   Returns the number of lines. */
#define JW_OSD_SCREEN_LINE_MAX 256
int jw_osd_screen_wrap(const char *text, int max_w, jw_osd_measure_fn measure,
                       void *ctx, char lines[][JW_OSD_SCREEN_LINE_MAX], int max_lines);

/* The framebuffer as the kernel describes it. */
typedef struct {
    int width, height;          /* visible pixels (xres, yres) */
    int x_offset, y_offset;     /* the visible part within the virtual one */
    int line_length;            /* bytes per row */
    int bits_per_pixel;         /* only 32 is drawn */
    int red_shift, green_shift, blue_shift;
} jw_osd_fb_info;

/* Quarter turns clockwise from the framebuffer to the picture the user sees,
   for a w x h picture: none when the sizes agree, the board's otherwise (the
   MLP1's portrait panel sits on its side). */
int jw_osd_screen_fb_turn(const jw_osd_fb_info *fb, int w, int h, int board_turn);

/* Row `fb_y` of the framebuffer, `fb->width` pixels at 4 bytes each, from a
   w x h picture of 0xRRGGBB pixels. Parts of the framebuffer the turned
   picture doesn't cover are black. */
void jw_osd_screen_fb_row(const uint32_t *picture, int w, int h,
                          const jw_osd_fb_info *fb, int turn, int fb_y,
                          uint8_t *out);

#endif /* JW_OSD_SCREEN_H */
