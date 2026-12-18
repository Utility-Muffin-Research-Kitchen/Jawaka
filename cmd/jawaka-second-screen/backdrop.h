#ifndef JW_SECOND_SCREEN_BACKDROP_H
#define JW_SECOND_SCREEN_BACKDROP_H

/* What lies behind the game view and the status view: the theme's own
   background, with a wash of the theme's accent color across the top that
   eases out down the picture and is gone two thirds of the way down. Every
   game, system and app gets the same one, with art or without, and so does
   the clock, so the screen goes with the one above whatever is selected.
 *
 * Only the accent's hue is taken. The wash sets its own lightness and
 * strength from the background, a little deeper than a light one and
 * lighter than a dark one, so no theme's accent turns to mud in it. A gray
 * accent has no hue to take, and the background stays plain.
 *
 * The text lies on the wash, so the wash is held back until the text reads:
 * the theme's text color at 7:1 and its muted color at 4.5:1 (WCAG's
 * ratios) against every pixel of it, or at nine tenths of what the theme's
 * own background gives them, whichever is less.
 *
 * A row of the wash is one color, dithered so the slow gradient shows no
 * bands. No display, no SDL. */

#include "internal/second_screen/scene.h"

#include <stdint.h>

#define JW_SECOND_CONTRAST_TEXT  7.0
#define JW_SECOND_CONTRAST_MUTED 4.5

/* Draw the backdrop for `colors`: w x h `pixels` of 0xRRGGBB. `rows`, when
   given, gets each of the h rows' own color, which is what to paint over a
   part of a row with (the synopsis as it scrolls). */
void jw_second_backdrop_draw(const jw_second_colors *colors, uint32_t *pixels, int w, int h,
                             uint32_t *rows);

/* The least contrast the backdrop leaves `rgb` against any of its pixels:
   `asked`, or nine tenths of what `rgb` has on `background`. */
double jw_second_backdrop_contrast_kept(uint32_t rgb, uint32_t background, double asked);

/* WCAG's contrast ratio between two colors, 1 to 21. */
double jw_second_contrast(uint32_t rgb_a, uint32_t rgb_b);

#endif /* JW_SECOND_SCREEN_BACKDROP_H */
