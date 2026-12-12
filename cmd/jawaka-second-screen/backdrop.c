/* The game view's backdrop; see backdrop.h. */
#include "cmd/jawaka-second-screen/backdrop.h"

#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

/* The wash at the top of the picture is this far from the background in
   lightness (OKLab's L, 0..1): a little deeper on a light theme, lighter on
   a dark one. And this strong (OKLab's chroma), less where the screen
   can't show that much of the hue. */
#define JW_BACKDROP_LIGHT_STEP (-0.045)
#define JW_BACKDROP_DARK_STEP 0.15
#define JW_BACKDROP_LIGHT_CHROMA 0.085
#define JW_BACKDROP_DARK_CHROMA 0.11
/* An accent with less color than this (chroma) washes fainter, in
   proportion; with next to none, not at all. */
#define JW_BACKDROP_FULL_CHROMA 0.09
/* The wash is gone this far down the picture, in parts of its height. */
#define JW_BACKDROP_REACH 0.66
/* The text keeps this much of the contrast the theme gives it, where that
   is less than what WCAG asks (backdrop.h). */
#define JW_BACKDROP_KEEP 0.9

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

/* OKLab: a color space where equal steps look equal, so a hue can be kept
   while its lightness and strength are set, and a blend between two colors
   passes through no gray. Channels in and out are sRGB, 0..1. */
static double jw__linear(double c) {
    return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
}

static double jw__encoded(double c) {
    return c <= 0.0031308 ? c * 12.92 : 1.055 * pow(c, 1.0 / 2.4) - 0.055;
}

static void jw__to_lab(const double rgb[3], double lab[3]) {
    double r = jw__linear(rgb[0]), g = jw__linear(rgb[1]), b = jw__linear(rgb[2]);
    double l = cbrt(0.4122214708 * r + 0.5363325363 * g + 0.0514459929 * b);
    double m = cbrt(0.2119034982 * r + 0.6806995451 * g + 0.1073969566 * b);
    double s = cbrt(0.0883024619 * r + 0.2817188376 * g + 0.6299787005 * b);
    lab[0] = 0.2104542553 * l + 0.7936177850 * m - 0.0040720468 * s;
    lab[1] = 1.9779984951 * l - 2.4285922050 * m + 0.4505937099 * s;
    lab[2] = 0.0259040371 * l + 0.7827717662 * m - 0.8086757660 * s;
}

/* False when the screen can't show the color; `rgb` is then the nearest it
   can, channel by channel. */
static bool jw__from_lab(const double lab[3], double rgb[3]) {
    double l = lab[0] + 0.3963377774 * lab[1] + 0.2158037573 * lab[2];
    double m = lab[0] - 0.1055613458 * lab[1] - 0.0638541728 * lab[2];
    double s = lab[0] - 0.0894841775 * lab[1] - 1.2914855480 * lab[2];
    l = l * l * l;
    m = m * m * m;
    s = s * s * s;
    double linear[3] = {
        4.0767416621 * l - 3.3077115913 * m + 0.2309699292 * s,
        -1.2684380046 * l + 2.6097574011 * m - 0.3413193965 * s,
        -0.0041960863 * l - 0.7034186147 * m + 1.7076147010 * s,
    };
    bool shown = true;
    for (int c = 0; c < 3; c++) {
        if (linear[c] < -0.0005 || linear[c] > 1.0005) shown = false;
        rgb[c] = jw__encoded(linear[c] < 0.0 ? 0.0 : linear[c] > 1.0 ? 1.0 : linear[c]);
    }
    return shown;
}

static void jw__channels(uint32_t rgb, double out[3]) {
    for (int c = 0; c < 3; c++) out[c] = ((rgb >> (16 - c * 8)) & 0xFFu) / 255.0;
}

static uint32_t jw__packed(const double rgb[3]) {
    uint32_t pixel = 0;
    for (int c = 0; c < 3; c++) {
        int value = (int)(rgb[c] * 255.0 + 0.5);
        pixel = (pixel << 8) | (uint32_t)(value < 0 ? 0 : value > 255 ? 255 : value);
    }
    return pixel;
}

/* An ordered dither: the steps between two of a channel's 256 levels,
   spread over eight by eight pixels, so a slow gradient shows no bands. */
static const uint8_t kDither[8][8] = {
    { 0, 32, 8, 40, 2, 34, 10, 42 },   { 48, 16, 56, 24, 50, 18, 58, 26 },
    { 12, 44, 4, 36, 14, 46, 6, 38 },  { 60, 28, 52, 20, 62, 30, 54, 22 },
    { 3, 35, 11, 43, 1, 33, 9, 41 },   { 51, 19, 59, 27, 49, 17, 57, 25 },
    { 15, 47, 7, 39, 13, 45, 5, 37 },  { 63, 31, 55, 23, 61, 29, 53, 21 },
};

double jw_second_backdrop_contrast_kept(uint32_t rgb, uint32_t background, double asked) {
    double kept = jw_second_contrast(rgb, background) * JW_BACKDROP_KEEP;
    return kept < asked ? kept : asked;
}

/* The color the wash has at the top: the accent's hue, at a lightness and
   a strength set from the theme's background, so a dull accent washes as
   cleanly as a bright one. Then as much of that as leaves the text what
   backdrop.h promises it. In OKLab. */
static void jw__wash_top(const jw_second_colors *colors, const double back[3], double top[3]) {
    double accent_rgb[3], accent[3];
    jw__channels(colors->accent, accent_rgb);
    jw__to_lab(accent_rgb, accent);
    double strength = sqrt(accent[1] * accent[1] + accent[2] * accent[2]);
    memcpy(top, back, sizeof(double) * 3);
    if (strength < 0.005) return;   /* a gray accent: no hue to take */

    bool light = back[0] >= 0.5;
    double chroma = light ? JW_BACKDROP_LIGHT_CHROMA : JW_BACKDROP_DARK_CHROMA;
    if (strength < JW_BACKDROP_FULL_CHROMA) chroma *= strength / JW_BACKDROP_FULL_CHROMA;
    double wanted[3] = { back[0] + (light ? JW_BACKDROP_LIGHT_STEP : JW_BACKDROP_DARK_STEP), 0, 0 };
    if (wanted[0] < 0.0) wanted[0] = 0.0;
    if (wanted[0] > 1.0) wanted[0] = 1.0;
    /* As strong as the screen shows at that lightness. */
    for (int tries = 0; tries < 24; tries++, chroma *= 0.9) {
        double shown[3];
        wanted[1] = accent[1] / strength * chroma;
        wanted[2] = accent[2] / strength * chroma;
        if (jw__from_lab(wanted, shown)) break;
    }

    double text_needs = jw_second_backdrop_contrast_kept(colors->text, colors->background,
                                                         JW_SECOND_CONTRAST_TEXT);
    double muted_needs = jw_second_backdrop_contrast_kept(colors->muted, colors->background,
                                                          JW_SECOND_CONTRAST_MUTED);
    double share = 1.0;
    for (int tries = 0; tries < 24; tries++, share *= 0.85) {
        double shown[3];
        for (int c = 0; c < 3; c++) top[c] = back[c] + (wanted[c] - back[c]) * share;
        jw__from_lab(top, shown);
        /* The dither puts a pixel a level above its row's color or a
           level below: the text has to read on both. */
        bool reads = true;
        for (int step = -1; step <= 1 && reads; step += 2) {
            double near[3];
            for (int c = 0; c < 3; c++) near[c] = shown[c] + step / 255.0;
            uint32_t pixel = jw__packed(near);
            reads = jw_second_contrast(colors->text, pixel) >= text_needs &&
                    jw_second_contrast(colors->muted, pixel) >= muted_needs;
        }
        if (reads) return;
    }
    memcpy(top, back, sizeof(double) * 3);
}

void jw_second_backdrop_draw(const jw_second_colors *colors, uint32_t *pixels, int w, int h,
                             uint32_t *rows) {
    if (!colors || !pixels || w <= 0 || h <= 0) return;
    uint32_t plain = colors->background & 0xFFFFFFu;
    double back_rgb[3], back[3], top[3];
    jw__channels(plain, back_rgb);
    jw__to_lab(back_rgb, back);
    jw__wash_top(colors, back, top);
    double reach = h * JW_BACKDROP_REACH;
    for (int y = 0; y < h; y++) {
        double left = y >= reach ? 0.0 : 1.0 - y / reach;
        left = left * left * (3.0 - 2.0 * left);
        /* This row's color, each channel with 8 bits to spare for the
           dither. Under the wash, the theme's own background to the bit. */
        double lab[3], row[3];
        for (int c = 0; c < 3; c++) lab[c] = back[c] + (top[c] - back[c]) * left;
        jw__from_lab(lab, row);
        uint32_t own = jw__packed(row);
        bool washed = left > 0.0 && own != plain;
        if (!washed) own = plain;
        if (rows) rows[y] = own;
        int32_t level[3];
        for (int c = 0; c < 3; c++) level[c] = (int32_t)(row[c] * 255.0 * 256.0 + 0.5);
        uint32_t *dst = pixels + (size_t)y * (size_t)w;
        const uint8_t *dither = kDither[y & 7];
        for (int x = 0; x < w; x++) {
            if (!washed) {
                dst[x] = plain;
                continue;
            }
            /* 0..252 and 2 more: as often a level up as a level down. */
            int32_t noise = dither[x & 7] * 4 + 2;
            uint32_t pixel = 0;
            for (int c = 0; c < 3; c++) {
                int32_t value = (level[c] + noise) >> 8;
                pixel = (pixel << 8) | (uint32_t)(value < 0 ? 0 : value > 255 ? 255 : value);
            }
            dst[x] = pixel;
        }
    }
}
