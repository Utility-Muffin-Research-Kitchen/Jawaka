#ifndef JW_SECOND_SCREEN_PAINT_H
#define JW_SECOND_SCREEN_PAINT_H

/* Drawing into the second screen's picture: opaque 0xRRGGBB pixels, a row
   after a row, as jw_second_screen_render gets it. Everything clips to the
   picture, and edges are softened by coverage, so nothing here needs a
   second pass. No display and no SDL video: SDL only for the text's
   surfaces. */

#include <SDL.h>
#include <stdint.h>

typedef struct {
    uint32_t *pixels;
    int w, h;
} jw_second_canvas;

void jw_second_paint_fill(jw_second_canvas *canvas, uint32_t rgb);

/* A filled rectangle with round corners; `alpha` 0..255 over what is there. */
void jw_second_paint_round_rect(jw_second_canvas *canvas, int x, int y, int w, int h,
                                int radius, uint32_t rgb, int alpha);

/* The soft shadow a round-cornered box casts: black, `alpha` (0..255) under
   the box and a little below it, gone `reach` pixels out. Drawn before the
   box, which covers its middle; nothing is drawn there. */
void jw_second_paint_shadow(jw_second_canvas *canvas, int x, int y, int w, int h,
                            int radius, int reach, int alpha);

/* A shape given as a function over the unit square (u right, v down): what
   the point is part of. Drawn into a size x size box. */
typedef enum {
    JW_SECOND_SHAPE_OUT = 0,
    JW_SECOND_SHAPE_LIT,    /* drawn in the first color */
    JW_SECOND_SHAPE_DIM,    /* drawn in the second: a bar the level doesn't reach */
} jw_second_shape_part;
typedef jw_second_shape_part (*jw_second_shape_fn)(double u, double v, const void *ctx);
void jw_second_paint_shape(jw_second_canvas *canvas, int x, int y, int size,
                           jw_second_shape_fn shape, const void *ctx,
                           uint32_t lit_rgb, uint32_t dim_rgb);

/* The same for a shape that is drawn often: how it covers its box is worked
   out once for each size and `variant`, which is the int its `ctx` points to,
   and kept until jw_second_paint_shutdown. */
void jw_second_paint_shape_kept(jw_second_canvas *canvas, int x, int y, int size,
                                jw_second_shape_fn shape, int variant,
                                uint32_t lit_rgb, uint32_t dim_rgb);
void jw_second_paint_shutdown(void);

/* SDL_ttf's blended text (ARGB8888, straight alpha) in `rgb`. */
void jw_second_paint_text(jw_second_canvas *canvas, SDL_Surface *text, int x, int y,
                          uint32_t rgb);

/* An image of premultiplied RGBA bytes, its corners rounded. */
void jw_second_paint_image(jw_second_canvas *canvas, const uint8_t *rgba, int image_w,
                           int image_h, int x, int y, int radius);

/* `over` at `alpha` (0..255) on `under`. */
uint32_t jw_second_paint_mix(uint32_t under, uint32_t over, int alpha);

#endif /* JW_SECOND_SCREEN_PAINT_H */
