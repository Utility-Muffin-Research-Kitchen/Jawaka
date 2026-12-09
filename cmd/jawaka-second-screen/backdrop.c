/* The game view's backdrop; see backdrop.h. */
#include "cmd/jawaka-second-screen/backdrop.h"

#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

/* The glow is worked out on a grid this many pixels to a cell each way and
   stretched over the picture: there is nothing finer in it to lose. */
#define JW_BACKDROP_CELL 8
/* How much of its color the glow has at its middle (0..1), and how far it
   reaches, in parts of the picture's shorter side: a cover's own color, the
   accent color behind a logo, and the accent color behind a cover that has
   no color to speak of. */
#define JW_BACKDROP_COVER_GLOW 0.32
#define JW_BACKDROP_COVER_REACH 0.30
#define JW_BACKDROP_LOGO_GLOW 0.34
#define JW_BACKDROP_LOGO_REACH 0.42
#define JW_BACKDROP_FAINT_GLOW 0.16
/* From the plain background under the text out to the glow: over this many
   pixels of a 1024x768 picture. */
#define JW_BACKDROP_FEATHER 96

static double jw__light(uint32_t channel) {
    double c = channel / 255.0;
    return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
}

double jw_second_contrast(uint32_t rgb_a, uint32_t rgb_b) {
    double a = 0.2126 * jw__light((rgb_a >> 16) & 0xFFu) + 0.7152 * jw__light((rgb_a >> 8) & 0xFFu) +
               0.0722 * jw__light(rgb_a & 0xFFu);
    double b = 0.2126 * jw__light((rgb_b >> 16) & 0xFFu) + 0.7152 * jw__light((rgb_b >> 8) & 0xFFu) +
               0.0722 * jw__light(rgb_b & 0xFFu);
    return a > b ? (a + 0.05) / (b + 0.05) : (b + 0.05) / (a + 0.05);
}

/* The art's main color: the hue most of its color is in, from a few
   thousand of its pixels, brought up to a strength that shows as a glow.
   False for art that is gray or dark all over: nothing to glow with. */
#define JW_HUES 24
static bool jw__main_color(const unsigned char *pixels, int w, int h, float rgb[3]) {
    double weight[JW_HUES] = { 0 }, sums[JW_HUES][3] = { { 0 } };
    double seen = 0.0, colored = 0.0;
    int step_x = w / 64 > 1 ? w / 64 : 1, step_y = h / 64 > 1 ? h / 64 : 1;
    for (int y = step_y / 2; y < h; y += step_y) {
        const unsigned char *src = pixels + ((size_t)y * (size_t)w + (size_t)(step_x / 2)) * 4u;
        for (int x = step_x / 2; x < w; x += step_x, src += (size_t)step_x * 4u) {
            double alpha = src[3] / 255.0;
            int most = src[0] > src[1] ? src[0] : src[1], least = src[0] < src[1] ? src[0] : src[1];
            if (src[2] > most) most = src[2];
            if (src[2] < least) least = src[2];
            int chroma = most - least;
            seen += alpha;
            if (chroma < 32 || most < 48) continue;   /* gray, or too dark to have a color */
            double hue;
            if (most == src[0]) hue = (double)(src[1] - src[2]) / chroma + (src[1] < src[2] ? 6 : 0);
            else if (most == src[1]) hue = (double)(src[2] - src[0]) / chroma + 2;
            else hue = (double)(src[0] - src[1]) / chroma + 4;
            int bin = (int)(hue * JW_HUES / 6.0) % JW_HUES;
            double share = alpha * chroma / 255.0;
            weight[bin] += share;
            for (int c = 0; c < 3; c++) sums[bin][c] += share * src[c];
            colored += share;
        }
    }
    if (seen <= 0.0 || colored / seen < 0.05) return false;
    /* The hue with its two neighbors: one color's shades fall side by side. */
    int best = 0;
    double best_weight = -1.0;
    for (int bin = 0; bin < JW_HUES; bin++) {
        double near = weight[(bin + JW_HUES - 1) % JW_HUES] + weight[bin] +
                      weight[(bin + 1) % JW_HUES];
        if (near > best_weight) {
            best_weight = near;
            best = bin;
        }
    }
    double most = 0.0;
    for (int c = 0; c < 3; c++) {
        rgb[c] = (float)((sums[(best + JW_HUES - 1) % JW_HUES][c] + sums[best][c] +
                          sums[(best + 1) % JW_HUES][c]) / best_weight);
        if (rgb[c] > most) most = rgb[c];
    }
    if (most < 1.0) return false;
    if (most < 215.0) {
        for (int c = 0; c < 3; c++) rgb[c] = (float)(rgb[c] * 215.0 / most);
    }
    return true;
}

/* A pixel's distance from the text along one axis, 0 inside it. */
static int jw__outside(int at, int from, int to) {
    return at < from ? from - at : at >= to ? at - to + 1 : 0;
}

/* How much of the glow is left `distance` pixels from the text, in
   4096ths: none at the text, all of it a feather away. */
static int jw__glow_left(double distance, double feather) {
    double away = distance >= feather ? 1.0 : distance / feather;
    return (int)(away * away * (3.0 - 2.0 * away) * 4096.0 + 0.5);
}

/* An ordered dither: the steps between two of a channel's 256 levels,
   spread over eight by eight pixels, so a slow gradient shows no bands. */
static const uint8_t kDither[8][8] = {
    { 0, 32, 8, 40, 2, 34, 10, 42 },   { 48, 16, 56, 24, 50, 18, 58, 26 },
    { 12, 44, 4, 36, 14, 46, 6, 38 },  { 60, 28, 52, 20, 62, 30, 54, 22 },
    { 3, 35, 11, 43, 1, 33, 9, 41 },   { 51, 19, 59, 27, 49, 17, 57, 25 },
    { 15, 47, 7, 39, 13, 45, 5, 37 },  { 63, 31, 55, 23, 61, 29, 53, 21 },
};

/* Where a picture's pixel falls on the grid: the cell before it and how far
   toward the next, in 256ths. */
static void jw__grid_place(int at, int size, int cells, int *cell, int *part) {
    double place = (at + 0.5) * cells / size - 0.5;
    if (place < 0.0) place = 0.0;
    if (place > cells - 1) place = cells - 1;
    int before = (int)place;
    if (before > cells - 2) before = cells - 2;
    *cell = before;
    *part = (int)((place - before) * 256.0 + 0.5);
}

/* The background with `rgb` glowing around the middle of the art,
   `strength` of it there, fading over `reach` of the picture's shorter
   side, and gone at the text. */
static uint32_t *jw__glow(const jw_second_backdrop_spec *spec, const float rgb[3],
                          double strength, double reach) {
    int w = spec->w, h = spec->h;
    int grid_w = (w + JW_BACKDROP_CELL - 1) / JW_BACKDROP_CELL;
    int grid_h = (h + JW_BACKDROP_CELL - 1) / JW_BACKDROP_CELL;
    if (grid_w < 2) grid_w = 2;
    if (grid_h < 2) grid_h = 2;
    bool has_text = spec->text_x1 > spec->text_x0 && spec->text_y1 > spec->text_y0;
    int shorter = w < h ? w : h;
    double feather = JW_BACKDROP_FEATHER * shorter / 768.0;
    if (feather < 1.0) feather = 1.0;
    double spread = shorter * reach;

    uint32_t *out = malloc(sizeof(uint32_t) * (size_t)w * (size_t)h);
    /* How much glow each cell has, with 16 bits to spare for the dither. */
    uint16_t *cells = malloc(sizeof(uint16_t) * (size_t)grid_w * (size_t)grid_h);
    int *cell_x = malloc(sizeof(int) * (size_t)w * 3u);
    int32_t *rows = malloc(sizeof(int32_t) * (size_t)w * 2u);
    if (!out || !cells || !cell_x || !rows) {
        free(out);
        free(cells);
        free(cell_x);
        free(rows);
        return NULL;
    }
    for (int gy = 0; gy < grid_h; gy++) {
        for (int gx = 0; gx < grid_w; gx++) {
            double dx = (gx + 0.5) * JW_BACKDROP_CELL - spec->glow_x;
            double dy = (gy + 0.5) * JW_BACKDROP_CELL - spec->glow_y;
            cells[(size_t)gy * (size_t)grid_w + (size_t)gx] =
                (uint16_t)(65535.0 * strength * exp(-(dx * dx + dy * dy) / (2.0 * spread * spread)));
        }
    }
    int *part_x = cell_x + w, *left_x = cell_x + 2 * w;
    for (int x = 0; x < w; x++) {
        jw__grid_place(x, w, grid_w, &cell_x[x], &part_x[x]);
        /* Beside the text, level with it: the distance is across only. */
        left_x[x] = has_text ? jw__glow_left(jw__outside(x, spec->text_x0, spec->text_x1), feather)
                             : 4096;
    }
    int32_t back[3], color[3];
    for (int c = 0; c < 3; c++) {
        back[c] = (int32_t)((spec->colors.background >> (16 - c * 8)) & 0xFFu);
        color[c] = (int32_t)(rgb[c] + 0.5f) - back[c];
    }

    int32_t *upper = rows, *lower = rows + w;
    int upper_row = -1, lower_row = -1;
    for (int y = 0; y < h; y++) {
        int cell_y, part_y;
        jw__grid_place(y, h, grid_h, &cell_y, &part_y);
        /* The two grid rows this one lies between, stretched across. */
        for (int which = 0; which < 2; which++) {
            int wanted = cell_y + which;
            int32_t **row = which ? &lower : &upper;
            int *row_at = which ? &lower_row : &upper_row;
            if (*row_at == wanted) continue;
            if (!which && lower_row == wanted) {
                int32_t *swap = upper;
                upper = lower;
                lower = swap;
                upper_row = lower_row;
                lower_row = -1;
                continue;
            }
            const uint16_t *line = cells + (size_t)wanted * (size_t)grid_w;
            for (int x = 0; x < w; x++) {
                const uint16_t *left = line + cell_x[x];
                (*row)[x] = (left[0] * (256 - part_x[x]) + left[1] * part_x[x]) >> 8;
            }
            *row_at = wanted;
        }
        int down = has_text ? jw__outside(y, spec->text_y0, spec->text_y1) : 0;
        int left_down = down ? jw__glow_left(down, feather) : 0;
        uint32_t *dst = out + (size_t)y * (size_t)w;
        const uint8_t *dither = kDither[y & 7];
        for (int x = 0; x < w; x++) {
            int left = left_x[x];
            if (down) {
                /* Above or below the text; off its corners, the distance
                   to the corner. */
                int across = jw__outside(x, spec->text_x0, spec->text_x1);
                left = across
                    ? jw__glow_left(sqrt((double)across * across + (double)down * down), feather)
                    : left_down;
            }
            /* The glow here, 0..65535, and each channel that far from the
               background toward the color, with 8 bits for the dither. */
            int32_t glow = ((upper[x] * (256 - part_y) + lower[x] * part_y) >> 8) * left / 4096;
            int32_t noise = dither[x & 7] * 4 + 2;
            uint32_t pixel = 0;
            for (int c = 0; c < 3; c++) {
                int32_t value = (back[c] * 256 + color[c] * glow / 256 + noise) >> 8;
                pixel = (pixel << 8) | (uint32_t)(value < 0 ? 0 : value > 255 ? 255 : value);
            }
            dst[x] = pixel;
        }
    }
    free(cells);
    free(cell_x);
    free(rows);
    return out;
}

static void jw__accent(const jw_second_backdrop_spec *spec, float rgb[3]) {
    for (int c = 0; c < 3; c++) rgb[c] = (float)((spec->colors.accent >> (16 - c * 8)) & 0xFFu);
}

uint32_t *jw_second_backdrop_for_cover(const unsigned char *pixels, int w, int h,
                                       const jw_second_backdrop_spec *spec) {
    if (!pixels || w <= 0 || h <= 0 || !spec || spec->w <= 0 || spec->h <= 0) return NULL;
    float rgb[3];
    if (jw__main_color(pixels, w, h, rgb)) {
        return jw__glow(spec, rgb, JW_BACKDROP_COVER_GLOW, JW_BACKDROP_COVER_REACH);
    }
    jw__accent(spec, rgb);
    return jw__glow(spec, rgb, JW_BACKDROP_FAINT_GLOW, JW_BACKDROP_COVER_REACH);
}

uint32_t *jw_second_backdrop_for_logo(const jw_second_backdrop_spec *spec) {
    if (!spec || spec->w <= 0 || spec->h <= 0) return NULL;
    float rgb[3];
    jw__accent(spec, rgb);
    return jw__glow(spec, rgb, JW_BACKDROP_LOGO_GLOW, JW_BACKDROP_LOGO_REACH);
}
