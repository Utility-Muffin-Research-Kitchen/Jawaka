/* Drawing into the second screen's picture; see paint.h. */
#include "cmd/jawaka-second-screen/paint.h"

#include <math.h>
#include <stdbool.h>
#include <string.h>

uint32_t jw_second_paint_mix(uint32_t under, uint32_t over, int alpha) {
    if (alpha <= 0) return under & 0xFFFFFFu;
    if (alpha >= 255) return over & 0xFFFFFFu;
    uint32_t weight = (uint32_t)alpha, out = 0;
    for (int shift = 0; shift <= 16; shift += 8) {
        uint32_t top = (over >> shift) & 0xFFu, bottom = (under >> shift) & 0xFFu;
        out |= ((top * weight + bottom * (255u - weight) + 127u) / 255u) << shift;
    }
    return out;
}

static void jw__blend(jw_second_canvas *canvas, int x, int y, uint32_t rgb, int alpha) {
    if (x < 0 || y < 0 || x >= canvas->w || y >= canvas->h) return;
    uint32_t *dst = &canvas->pixels[(size_t)y * (size_t)canvas->w + (size_t)x];
    *dst = jw_second_paint_mix(*dst, rgb, alpha);
}

void jw_second_paint_fill(jw_second_canvas *canvas, uint32_t rgb) {
    if (!canvas || !canvas->pixels) return;
    size_t count = (size_t)canvas->w * (size_t)canvas->h;
    for (size_t i = 0; i < count; i++) canvas->pixels[i] = rgb & 0xFFFFFFu;
}

/* How much of the pixel at (px, py) a round-cornered box covers, 0..255: all
   of it but near a corner, where the distance to the corner's center says. */
static int jw__corner_coverage(int px, int py, int x, int y, int w, int h, int radius) {
    if (radius <= 0) return 255;
    double cx, cy;
    if (px < x + radius) cx = x + radius;
    else if (px >= x + w - radius) cx = x + w - radius;
    else return 255;
    if (py < y + radius) cy = y + radius;
    else if (py >= y + h - radius) cy = y + h - radius;
    else return 255;
    double dx = px + 0.5 - cx, dy = py + 0.5 - cy;
    double edge = radius - sqrt(dx * dx + dy * dy) + 0.5;
    if (edge <= 0.0) return 0;
    return edge >= 1.0 ? 255 : (int)(edge * 255.0);
}

void jw_second_paint_round_rect(jw_second_canvas *canvas, int x, int y, int w, int h,
                                int radius, uint32_t rgb, int alpha) {
    if (!canvas || !canvas->pixels || w <= 0 || h <= 0 || alpha <= 0) return;
    if (alpha > 255) alpha = 255;
    if (radius * 2 > w) radius = w / 2;
    if (radius * 2 > h) radius = h / 2;
    for (int py = y; py < y + h; py++) {
        if (py < 0 || py >= canvas->h) continue;
        for (int px = x; px < x + w; px++) {
            int coverage = jw__corner_coverage(px, py, x, y, w, h, radius);
            if (coverage) jw__blend(canvas, px, py, rgb, coverage * alpha / 255);
        }
    }
}

void jw_second_paint_shadow(jw_second_canvas *canvas, int x, int y, int w, int h,
                            int radius, int reach, int alpha) {
    if (!canvas || !canvas->pixels || w <= 0 || h <= 0 || reach <= 0 || alpha <= 0) return;
    if (alpha > 255) alpha = 255;
    if (radius * 2 > w) radius = w / 2;
    if (radius * 2 > h) radius = h / 2;
    /* The light comes from above: the shadow lies a little lower than what
       casts it. */
    int drop = reach / 3;
    double middle_x = x + w / 2.0, middle_y = y + drop + h / 2.0;
    double half_w = w / 2.0 - radius, half_h = h / 2.0 - radius;
    for (int py = y + drop - reach; py < y + drop + h + reach; py++) {
        if (py < 0 || py >= canvas->h) continue;
        bool beside = py >= y + radius && py < y + h - radius;
        for (int px = x - reach; px < x + w + reach; px++) {
            if (px < 0 || px >= canvas->w) continue;
            /* Under the box itself: never seen. */
            if (px >= x && px < x + w && py >= y && py < y + h &&
                (beside || (px >= x + radius && px < x + w - radius))) {
                continue;
            }
            /* How far outside the lowered box's round edge; under 0, inside. */
            double out_x = fabs(px + 0.5 - middle_x) - half_w;
            double out_y = fabs(py + 0.5 - middle_y) - half_h;
            double distance;
            if (out_x > 0.0 && out_y > 0.0) distance = sqrt(out_x * out_x + out_y * out_y);
            else distance = out_x > out_y ? out_x : out_y;
            distance -= radius;
            double shade = (reach - distance) / (1.5 * reach);
            if (shade <= 0.0) continue;
            if (shade > 1.0) shade = 1.0;
            shade = shade * shade * (3.0 - 2.0 * shade);
            jw__blend(canvas, px, py, 0x000000u, (int)(alpha * shade + 0.5));
        }
    }
}

/* Sixteen points a pixel: plenty for an icon a few dozen pixels across, and
   no shape needs its own edge code. */
#define JW_SHAPE_GRID 4

void jw_second_paint_shape(jw_second_canvas *canvas, int x, int y, int size,
                           jw_second_shape_fn shape, const void *ctx,
                           uint32_t lit_rgb, uint32_t dim_rgb) {
    if (!canvas || !canvas->pixels || !shape || size <= 0) return;
    const int points = JW_SHAPE_GRID * JW_SHAPE_GRID;
    for (int row = 0; row < size; row++) {
        for (int col = 0; col < size; col++) {
            int lit = 0, dim = 0;
            for (int sy = 0; sy < JW_SHAPE_GRID; sy++) {
                for (int sx = 0; sx < JW_SHAPE_GRID; sx++) {
                    double u = (col + (sx + 0.5) / JW_SHAPE_GRID) / size;
                    double v = (row + (sy + 0.5) / JW_SHAPE_GRID) / size;
                    jw_second_shape_part part = shape(u, v, ctx);
                    if (part == JW_SECOND_SHAPE_LIT) lit++;
                    else if (part == JW_SECOND_SHAPE_DIM) dim++;
                }
            }
            if (dim) jw__blend(canvas, x + col, y + row, dim_rgb, dim * 255 / points);
            if (lit) jw__blend(canvas, x + col, y + row, lit_rgb, lit * 255 / points);
        }
    }
}

void jw_second_paint_text(jw_second_canvas *canvas, SDL_Surface *text, int x, int y,
                          uint32_t rgb) {
    if (!canvas || !canvas->pixels || !text ||
        text->format->format != SDL_PIXELFORMAT_ARGB8888 || SDL_LockSurface(text) != 0) {
        return;
    }
    for (int row = 0; row < text->h; row++) {
        int py = y + row;
        if (py < 0 || py >= canvas->h) continue;
        const uint8_t *line = (const uint8_t *)text->pixels + (size_t)row * (size_t)text->pitch;
        for (int col = 0; col < text->w; col++) {
            uint32_t pixel;
            memcpy(&pixel, line + (size_t)col * 4u, sizeof(pixel));
            int alpha = (int)(pixel >> 24);
            if (alpha) jw__blend(canvas, x + col, py, rgb, alpha);
        }
    }
    SDL_UnlockSurface(text);
}

void jw_second_paint_image(jw_second_canvas *canvas, const uint8_t *rgba, int image_w,
                           int image_h, int x, int y, int radius) {
    if (!canvas || !canvas->pixels || !rgba || image_w <= 0 || image_h <= 0) return;
    if (radius * 2 > image_w) radius = image_w / 2;
    if (radius * 2 > image_h) radius = image_h / 2;
    for (int row = 0; row < image_h; row++) {
        int py = y + row;
        if (py < 0 || py >= canvas->h) continue;
        const uint8_t *src = rgba + (size_t)row * (size_t)image_w * 4u;
        for (int col = 0; col < image_w; col++, src += 4) {
            int px = x + col;
            if (px < 0 || px >= canvas->w || !src[3]) continue;
            uint32_t coverage =
                (uint32_t)jw__corner_coverage(px, py, x, y, image_w, image_h, radius);
            if (!coverage) continue;
            /* Premultiplied source over the picture, the corner's coverage
               scaling both its color and its alpha. */
            uint32_t *dst = &canvas->pixels[(size_t)py * (size_t)canvas->w + (size_t)px];
            uint32_t keep = 255u - (src[3] * coverage + 127u) / 255u;
            uint32_t out = 0;
            for (int channel = 0; channel < 3; channel++) {
                int shift = 16 - channel * 8;
                uint32_t over = (src[channel] * coverage + 127u) / 255u;
                uint32_t under = (*dst >> shift) & 0xFFu;
                uint32_t value = over + (under * keep + 127u) / 255u;
                out |= (value > 255u ? 255u : value) << shift;
            }
            *dst = out;
        }
    }
}
