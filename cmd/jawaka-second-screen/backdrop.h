#ifndef JW_SECOND_SCREEN_BACKDROP_H
#define JW_SECOND_SCREEN_BACKDROP_H

/* What lies behind the game view: the theme's own background, with a soft
   glow behind the art. A cover glows in its own main color, a logo (art.h)
   in the theme's accent, and so does a cover that is gray or dark all over,
   only fainter.
 *
 * The glow is gone where the text begins: under the text the picture is the
 * theme's background and nothing else, so the text reads there exactly as
 * the theme means it to (its text color at 7:1 and its muted color at
 * 4.5:1, WCAG's ratios, wherever the theme itself has them). Toward the
 * text it eases out, so there is no edge to see.
 *
 * Making one takes a few milliseconds: the art's thread does it with the
 * decode (art.c). No display, no SDL. */

#include "internal/second_screen/scene.h"

#include <stdint.h>

#define JW_SECOND_CONTRAST_TEXT  7.0
#define JW_SECOND_CONTRAST_MUTED 4.5

/* The picture a backdrop is for. Plain ints, so two can be compared as
   bytes. */
typedef struct {
    int w, h;                    /* its size; 0: no backdrop wanted */
    int text_x0, text_y0;        /* the part the text is in; */
    int text_x1, text_y1;        /*   x1 <= x0: no text */
    int glow_x, glow_y;          /* the middle of the art */
    jw_second_colors colors;
} jw_second_backdrop_spec;

/* The backdrop for a cover of w x h pixels of straight RGBA: spec->w x
   spec->h pixels of 0xRRGGBB the caller frees. NULL without memory. */
uint32_t *jw_second_backdrop_for_cover(const unsigned char *pixels, int w, int h,
                                       const jw_second_backdrop_spec *spec);

/* And for a logo. */
uint32_t *jw_second_backdrop_for_logo(const jw_second_backdrop_spec *spec);

/* WCAG's contrast ratio between two colors, 1 to 21. */
double jw_second_contrast(uint32_t rgb_a, uint32_t rgb_b);

#endif /* JW_SECOND_SCREEN_BACKDROP_H */
