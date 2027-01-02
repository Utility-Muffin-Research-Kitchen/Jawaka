/* The second screen's views; see render.h. */
#include "cmd/jawaka-second-screen/render.h"

#include "cmd/jawaka-osd/osd_layout.h"
#include "cmd/jawaka-osd/osd_screen.h"
#include "cmd/jawaka-second-screen/art.h"
#include "cmd/jawaka-second-screen/backdrop.h"
#include "cmd/jawaka-second-screen/fonts.h"
#include "cmd/jawaka-second-screen/icons.h"
#include "cmd/jawaka-second-screen/paint.h"

#include <SDL.h>
#include <SDL_ttf.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif

#define JW_PI 3.14159265358979323846

#define JW_TITLE_LINES 2           /* under an icon */
#define JW_DETAIL_TITLE_LINES 3    /* beside a game's art */
#define JW_SYNOPSIS_LINES 64
/* A synopsis that scrolls: this many pixels a second on a 1024x768 picture,
   a line every second and a half or so. */
#define JW_SCROLL_SPEED 22

/* Sizes for one picture. The launcher's text is 2 * (12 + CAT_FONT_BUMP)
   pixels on a 1024-wide panel, and everything here follows from that and
   from how the picture compares with 1024x768. */
typedef struct {
    int margin;        /* from every edge */
    int gap;           /* between blocks */
    int body_px;       /* the game's lines, the status items */
    int label_px;      /* a fact's label */
    int read_px;       /* what a game is about: a paragraph to read */
    int title_px;      /* the game's name; the clock's AM or PM */
    int clock_px;
    int hint_px;       /* the hints' labels */
    int button_px;     /* the hints' buttons */
    int least_px;      /* text made smaller to fit stops here: the smallest
                          text of the smallest setting */
    int icon;          /* a status icon's box */
    int radius;        /* the art's corners */
    int shadow;        /* how far the art's shadow reaches */
} jw_metrics;

static bool s_art_pending;
static jw_second_screen_layout s_layout;

/* What a game is about, set once: every line of it as a mask of how much
   of each pixel the text covers, as tall as the whole text. Kept from one
   picture to the next while the text, its size and its width stay. Nothing
   is set or measured again while it scrolls: a frame is rows of this mask
   over the background. */
static struct {
    char text[JW_SECOND_SCENE_LONG_MAX];
    int px, col_w;
    uint8_t *mask;      /* h rows of w, then one empty row, and room to read past it */
    uint8_t *inked;     /* for each of those rows: anything in it */
    int w, h;
} s_synopsis;

/* Where the last picture shows it, and how it moves there. */
static struct {
    bool on;
    int x, y, w, h;         /* its area: the picture's background and this text */
    int distance;           /* how far the text scrolls; 0: all of it fits */
    int edge;               /* how tall the soft edge is where text is cut */
    int move_ms;            /* how long one pass takes */
    uint32_t text_rgb, back_rgb;
    const uint32_t *back_rows;   /* on a backdrop: each row of the picture's own color */
} s_scroll;

/* The backdrop of every view but the dark one (backdrop.h), kept for as
   long as the picture's size and the theme stay the same. */
static struct {
    int w, h;
    jw_second_colors colors;
    uint32_t *pixels;       /* w x h */
    uint32_t *rows;         /* h: each row's own color */
} s_backdrop;

static int jw__scaled(double scale, double value) {
    int out = (int)(value * scale + 0.5);
    return out < 1 ? 1 : out;
}

static double jw__scale(int w, int h) {
    double scale = w / 1024.0;
    if (h / 768.0 < scale) scale = h / 768.0;
    return scale;
}

int jw_second_screen_margin(int w, int h) {
    return jw__scaled(jw__scale(w, h), 56);
}

static void jw__metrics_for(int w, int h, jw_metrics *metrics) {
    double scale = jw__scale(w, h);
    double base = 2.0 * (12 + jw_osd_font_bump(getenv("CAT_FONT_BUMP")));
    metrics->margin = jw_second_screen_margin(w, h);
    metrics->gap = jw__scaled(scale, 28);
    metrics->body_px = jw__scaled(scale, base);
    metrics->label_px = jw__scaled(scale, base * 0.8);
    metrics->read_px = jw__scaled(scale, base * 0.92);
    metrics->title_px = jw__scaled(scale, base * 1.5);
    metrics->clock_px = jw__scaled(scale, base * 5.0);
    metrics->hint_px = jw__scaled(scale, base * 0.9);
    metrics->button_px = jw__scaled(scale, base * 0.75);
    metrics->least_px = jw__scaled(scale, 2.0 * 12 * 0.75);
    metrics->icon = jw__scaled(scale, base * 1.4);
    metrics->radius = jw__scaled(scale, 14);
    metrics->shadow = jw__scaled(scale, 28);
}

static int jw__measure(void *ctx, const char *text) {
    int w = 0, h = 0;
    if (!ctx || !text || !text[0] || TTF_SizeUTF8((TTF_Font *)ctx, text, &w, &h) != 0) return 0;
    return w;
}

static void jw__text(jw_second_canvas *canvas, TTF_Font *font, const char *text,
                     int x, int y, uint32_t rgb) {
    if (!font || !text || !text[0]) return;
    SDL_Color white = { 255, 255, 255, 255 };
    SDL_Surface *rendered = TTF_RenderUTF8_Blended(font, text, white);
    if (!rendered) return;
    if (rendered->format->format != SDL_PIXELFORMAT_ARGB8888) {
        SDL_Surface *converted = SDL_ConvertSurfaceFormat(rendered, SDL_PIXELFORMAT_ARGB8888, 0);
        SDL_FreeSurface(rendered);
        rendered = converted;
        if (!rendered) return;
    }
    jw_second_paint_text(canvas, rendered, x, y, rgb);
    SDL_FreeSurface(rendered);
}

/* One line across the picture's middle. */
static void jw__text_centered(jw_second_canvas *canvas, TTF_Font *font, const char *text,
                              int y, uint32_t rgb) {
    jw__text(canvas, font, text, (canvas->w - jw__measure(font, text)) / 2, y, rgb);
}

/* ── The game ───────────────────────────────────────────────────────────── */

static void jw__backdrop_drop(void) {
    free(s_backdrop.pixels);
    free(s_backdrop.rows);
    memset(&s_backdrop, 0, sizeof(s_backdrop));
}

/* The picture behind the view. Without the memory for one, the view's own
   background stays. */
static void jw__draw_backdrop(jw_second_canvas *canvas, const jw_second_scene *scene) {
    size_t count = (size_t)canvas->w * (size_t)canvas->h;
    if (!s_backdrop.pixels || s_backdrop.w != canvas->w || s_backdrop.h != canvas->h ||
        memcmp(&s_backdrop.colors, &scene->colors, sizeof(scene->colors)) != 0) {
        jw__backdrop_drop();
        s_backdrop.pixels = malloc(count * sizeof(*s_backdrop.pixels));
        s_backdrop.rows = malloc((size_t)canvas->h * sizeof(*s_backdrop.rows));
        if (!s_backdrop.pixels || !s_backdrop.rows) {
            jw__backdrop_drop();
            return;
        }
        s_backdrop.w = canvas->w;
        s_backdrop.h = canvas->h;
        s_backdrop.colors = scene->colors;
        jw_second_backdrop_draw(&scene->colors, s_backdrop.pixels, canvas->w, canvas->h,
                                s_backdrop.rows);
    }
    memcpy(canvas->pixels, s_backdrop.pixels, count * sizeof(*canvas->pixels));
    s_layout.backdrop = true;
}

/* A shadow is black: on a light theme a little of it goes a long way. */
static int jw__shadow_alpha(const jw_second_scene *scene) {
    return jw_second_contrast(scene->colors.background, 0x000000u) > 6.0 ? 64 : 120;
}

/* A cover with round corners on its shadow; a logo as it is. */
static void jw__draw_art(jw_second_canvas *canvas, const jw_second_scene *scene,
                         const jw_second_art *art, int x, int y, const jw_metrics *metrics) {
    s_layout.art_x = x;
    s_layout.art_y = y;
    s_layout.art_w = art->w;
    s_layout.art_h = art->h;
    s_layout.logo = art->logo;
    if (art->logo) {
        jw_second_paint_image(canvas, art->rgba, art->w, art->h, x, y, 0);
        return;
    }
    jw_second_paint_shadow(canvas, x, y, art->w, art->h, metrics->radius, metrics->shadow,
                           jw__shadow_alpha(scene));
    jw_second_paint_image(canvas, art->rgba, art->w, art->h, x, y, metrics->radius);
}

/* A system or an app: its icon above, its name and a line or two under it,
   all in the middle. */
static void jw__draw_centered(jw_second_canvas *canvas, const jw_second_scene *scene,
                              const jw_metrics *metrics) {
    int max_w = canvas->w - 2 * metrics->margin;

    /* The text first: what it needs decides how tall the art may be. */
    char title[JW_TITLE_LINES][JW_OSD_SCREEN_LINE_MAX];
    TTF_Font *title_font = jw_second_font(scene->title, metrics->title_px, true);
    int title_n = title_font
        ? jw_osd_screen_wrap(scene->title, max_w, jw__measure, title_font, title, JW_TITLE_LINES)
        : 0;
    int title_skip = title_font ? TTF_FontLineSkip(title_font) : 0;

    char lines[JW_SECOND_SCENE_LINES][JW_SECOND_SCENE_TEXT_MAX + 4];
    TTF_Font *line_fonts[JW_SECOND_SCENE_LINES];
    int line_n = 0, lines_h = 0;
    for (int i = 0; i < scene->line_count && i < JW_SECOND_SCENE_LINES; i++) {
        TTF_Font *font = jw_second_font(scene->lines[i], metrics->body_px, false);
        if (!font || jw_osd_fit_text(scene->lines[i], max_w, jw__measure, font,
                                     lines[line_n], sizeof(lines[0])) <= 0) {
            continue;
        }
        line_fonts[line_n++] = font;
        lines_h += TTF_FontLineSkip(font);
    }
    int between = title_n && line_n ? metrics->gap / 3 : 0;
    int text_h = title_n * title_skip + between + lines_h;
    int text_y = canvas->h - metrics->margin - text_h;

    /* The art, in what is left above the text. Too little left (a huge font
       on a small panel) and the text has the picture to itself. */
    int box_h = canvas->h - 2 * metrics->margin - (text_h ? text_h + metrics->gap : 0);
    const jw_second_art *art = NULL;
    jw_second_art_state state = JW_SECOND_ART_NONE;
    if (box_h >= canvas->h / 5) {
        jw_second_art_place place;
        memset(&place, 0, sizeof(place));
        place.box_w = max_w;
        place.box_h = box_h;
        /* A logo: half the picture across at most, and air above and under. */
        place.logo_w = canvas->w / 2 < max_w ? canvas->w / 2 : max_w;
        place.logo_h = box_h * 4 / 5;
        place.room_y = metrics->margin;
        place.room_h = box_h;
        state = jw_second_art_get(scene->art, &place, &art);
    }
    s_art_pending = state == JW_SECOND_ART_PENDING;

    int y;
    if (state == JW_SECOND_ART_NONE) {
        y = (canvas->h - text_h) / 2;
    } else {
        /* The text keeps its place whether the art has arrived or not. */
        y = text_y;
        if (art) {
            jw__draw_art(canvas, scene, art, (canvas->w - art->w) / 2,
                         metrics->margin + (box_h - art->h) / 2, metrics);
        }
    }
    s_layout.text_x = metrics->margin;
    s_layout.text_y = y;
    s_layout.text_w = max_w;
    s_layout.text_h = text_h;
    for (int i = 0; i < title_n; i++, y += title_skip) {
        jw__text_centered(canvas, title_font, title[i], y, scene->colors.text);
    }
    y += between;
    for (int i = 0; i < line_n; i++) {
        jw__text_centered(canvas, line_fonts[i], lines[i], y, scene->colors.muted);
        y += TTF_FontLineSkip(line_fonts[i]);
    }
}

/* Even-odd: inside when a ray to the right crosses the outline an odd number
   of times. */
static bool jw__in_polygon(double u, double v, const double (*points)[2], int count) {
    bool inside = false;
    for (int i = 0, j = count - 1; i < count; j = i++) {
        double xi = points[i][0], yi = points[i][1];
        double xj = points[j][0], yj = points[j][1];
        if ((yi > v) != (yj > v) && u < (xj - xi) * (v - yi) / (yj - yi) + xi) inside = !inside;
    }
    return inside;
}

/* A star with five points; `ctx` is how many of its two halves are lit. */
static jw_second_shape_part jw__star_shape(double u, double v, const void *ctx) {
    static double corners[10][2];
    static bool made;
    if (!made) {
        for (int i = 0; i < 10; i++) {
            double angle = -JW_PI / 2.0 + i * JW_PI / 5.0;
            double reach = i % 2 ? 0.21 : 0.5;
            corners[i][0] = 0.5 + reach * cos(angle);
            corners[i][1] = 0.548 + reach * sin(angle);
        }
        made = true;
    }
    if (!jw__in_polygon(u, v, (const double (*)[2])corners, 10)) return JW_SECOND_SHAPE_OUT;
    int halves = *(const int *)ctx;
    return halves >= 2 || (halves == 1 && u < 0.5) ? JW_SECOND_SHAPE_LIT : JW_SECOND_SHAPE_DIM;
}

/* Where a cover would be: a frame with a hill and a sun in it. */
static jw_second_shape_part jw__no_art_shape(double u, double v, const void *ctx) {
    (void)ctx;
    static const double kHill[3][2] = { { 0.20, 0.72 }, { 0.42, 0.42 }, { 0.64, 0.72 } };
    static const double kFarHill[3][2] = { { 0.50, 0.72 }, { 0.66, 0.54 }, { 0.82, 0.72 } };
    bool frame = u >= 0.08 && u <= 0.92 && v >= 0.16 && v <= 0.84 &&
                 !(u >= 0.13 && u <= 0.87 && v >= 0.21 && v <= 0.79);
    double sun_x = u - 0.70, sun_y = v - 0.36;
    if (frame || sun_x * sun_x + sun_y * sun_y <= 0.06 * 0.06 ||
        jw__in_polygon(u, v, kHill, 3) || jw__in_polygon(u, v, kFarHill, 3)) {
        return JW_SECOND_SHAPE_LIT;
    }
    return JW_SECOND_SHAPE_OUT;
}

/* Black or white: the one that reads better on `rgb`. */
static uint32_t jw__ink_on(uint32_t rgb) {
    return jw_second_contrast(rgb, 0x000000u) >= jw_second_contrast(rgb, 0xFFFFFFu) ? 0x000000u
                                                                                    : 0xFFFFFFu;
}

/* Text without spaces wraps between any two characters, and a full stop or
   a comma can land at the start of a line, where Japanese and Chinese never
   put one. It goes back to the end of the line before, hanging a little
   into the margin. Returns the number of lines left. */
static int jw__hang_marks(char lines[][JW_OSD_SCREEN_LINE_MAX], int count) {
    static const char *const kMarks[] = {
        "\xE3\x80\x81", "\xE3\x80\x82", "\xEF\xBC\x8C", "\xEF\xBC\x8E", "\xEF\xBC\x81",
        "\xEF\xBC\x9F", "\xEF\xBC\x89", "\xE3\x80\x8D", "\xE3\x80\x8F", "\xE3\x80\x91",
    };   /* 、 。 ， ． ！ ？ ） 」 』 】 */
    for (int i = 1; i < count; i++) {
        for (size_t m = 0; m < sizeof(kMarks) / sizeof(kMarks[0]); m++) {
            size_t len = strlen(kMarks[m]), before = strlen(lines[i - 1]);
            if (strncmp(lines[i], kMarks[m], len) != 0 ||
                before + len >= JW_OSD_SCREEN_LINE_MAX ||
                (before >= 3 && strcmp(lines[i - 1] + before - 3, "...") == 0)) {
                continue;
            }
            memcpy(lines[i - 1] + before, kMarks[m], len + 1);
            size_t rest = len;
            while (lines[i][rest] == ' ') rest++;
            memmove(lines[i], lines[i] + rest, strlen(lines[i] + rest) + 1);
            break;
        }
        if (!lines[i][0]) {
            /* It was the whole line. */
            for (int j = i; j + 1 < count; j++) memcpy(lines[j], lines[j + 1], sizeof(lines[j]));
            count--;
            i--;
        }
    }
    return count;
}

/* Set the synopsis: wrap it to `col_w` and draw every line into the mask.
   False when there is nothing to show or no memory for it. */
static bool jw__synopsis_set(const char *synopsis, TTF_Font *font, int px, int col_w) {
    if (s_synopsis.mask && s_synopsis.px == px && s_synopsis.col_w == col_w &&
        strcmp(s_synopsis.text, synopsis) == 0) {
        return true;
    }
    free(s_synopsis.mask);
    free(s_synopsis.inked);
    memset(&s_synopsis, 0, sizeof(s_synopsis));

    /* A line break or a tab in it is a space here. */
    char text[JW_SECOND_SCENE_LONG_MAX];
    snprintf(text, sizeof(text), "%s", synopsis);
    for (char *c = text; *c; c++) {
        if ((unsigned char)*c < 0x20) *c = ' ';
    }
    static char lines[JW_SYNOPSIS_LINES][JW_OSD_SCREEN_LINE_MAX];
    int n = jw_osd_screen_wrap(text, col_w, jw__measure, font, lines, JW_SYNOPSIS_LINES);
    n = jw__hang_marks(lines, n);
    if (n <= 0) return false;

    /* Closer than the font sets its lines: a paragraph, not a list. A mark
       that hangs past the column's edge has a letter's width to hang in. */
    int line_h = px * 3 / 2;
    int w = col_w + px, h = (n - 1) * line_h + TTF_FontHeight(font);
    uint8_t *mask = calloc((size_t)w * (size_t)(h + 1) + 16u, 1);
    uint8_t *inked = calloc((size_t)h + 1u, 1);
    if (!mask || !inked) {
        free(mask);
        free(inked);
        return false;
    }
    SDL_Color white = { 255, 255, 255, 255 };
    for (int i = 0; i < n; i++) {
        SDL_Surface *line = TTF_RenderUTF8_Blended(font, lines[i], white);
        if (line && line->format->format != SDL_PIXELFORMAT_ARGB8888) {
            SDL_Surface *converted = SDL_ConvertSurfaceFormat(line, SDL_PIXELFORMAT_ARGB8888, 0);
            SDL_FreeSurface(line);
            line = converted;
        }
        if (!line || SDL_LockSurface(line) != 0) {
            if (line) SDL_FreeSurface(line);
            continue;
        }
        for (int row = 0; row < line->h && i * line_h + row < h; row++) {
            const uint8_t *src = (const uint8_t *)line->pixels + (size_t)row * (size_t)line->pitch;
            uint8_t *dst = mask + (size_t)(i * line_h + row) * (size_t)w;
            for (int col = 0; col < line->w && col < w; col++) {
                uint32_t pixel;
                memcpy(&pixel, src + (size_t)col * 4u, sizeof(pixel));
                uint8_t cover = (uint8_t)(pixel >> 24);
                /* Two lines' boxes overlap where one's descenders meet the
                   next one's accents. */
                if (cover > dst[col]) dst[col] = cover;
                if (cover) inked[i * line_h + row] = 1;
            }
        }
        SDL_UnlockSurface(line);
        SDL_FreeSurface(line);
    }
    snprintf(s_synopsis.text, sizeof(s_synopsis.text), "%s", synopsis);
    s_synopsis.px = px;
    s_synopsis.col_w = col_w;
    s_synopsis.mask = mask;
    s_synopsis.inked = inked;
    s_synopsis.w = w;
    s_synopsis.h = h;
    return true;
}

/* Where the text is `scroll_ms` after its picture came to rest: how far up
   it has moved, in 256ths of a pixel, and how much of it shows, 0..256.
   Returns how long it stays just so: 0 while it moves or fades, the rest of
   a pause in ms, -1 when it will not move again.
 *
 * A round: rest at the top, scroll to the end, rest there, fade out, fade
 * in at the top. No new round starts after JW_SECOND_SCROLL_STOP_MS: the
 * panel has long gone dark by then, and nobody told this program. */
static int jw__scroll_at(uint64_t scroll_ms, int *offset, int *shows) {
    *offset = 0;
    *shows = 256;
    if (!s_scroll.on || s_scroll.distance <= 0) return -1;
    uint64_t move = (uint64_t)s_scroll.move_ms;
    uint64_t round = JW_SECOND_SCROLL_REST_MS + move + JW_SECOND_SCROLL_END_MS +
                     2u * JW_SECOND_SCROLL_FADE_MS;
    uint64_t rounds = (JW_SECOND_SCROLL_STOP_MS + round - 1) / round;
    if (scroll_ms >= rounds * round) return -1;
    uint64_t at = scroll_ms % round;
    if (at < JW_SECOND_SCROLL_REST_MS) return (int)(JW_SECOND_SCROLL_REST_MS - at);
    at -= JW_SECOND_SCROLL_REST_MS;
    if (at < move) {
        *offset = (int)((uint64_t)s_scroll.distance * 256u * at / move);
        return 0;
    }
    at -= move;
    *offset = s_scroll.distance * 256;
    if (at < JW_SECOND_SCROLL_END_MS) return (int)(JW_SECOND_SCROLL_END_MS - at);
    at -= JW_SECOND_SCROLL_END_MS;
    if (at < JW_SECOND_SCROLL_FADE_MS) {
        *shows = (int)(256u - 256u * at / JW_SECOND_SCROLL_FADE_MS);
        return 0;
    }
    at -= JW_SECOND_SCROLL_FADE_MS;
    *offset = 0;
    *shows = (int)(256u * at / JW_SECOND_SCROLL_FADE_MS);
    return 0;
}

/* `count` pixels of one color. */
static void jw__synopsis_fill(uint32_t *dst, int count, uint32_t rgb) {
    int i = 0;
#if defined(__ARM_NEON)
    const uint32x4_t wide = vdupq_n_u32(rgb);
    for (; i + 4 <= count; i += 4) vst1q_u32(dst + i, wide);
#endif
    for (; i < count; i++) dst[i] = rgb;
}

/* One row of the synopsis's area: `count` pixels of the background with the
   text over it. `upper` and `lower` are the two rows of the mask the row
   lies between, `part` (0..255) of the way to the lower one, and `strength`
   (0..256) is how much of the text shows. Whole numbers only, sixteen
   pixels a step where the processor has the instructions, and the same
   pixels either way. */
static void jw__synopsis_row(uint32_t *dst, const uint8_t *upper, const uint8_t *lower,
                             int count, int part, int strength, uint32_t back) {
    uint32_t text = s_scroll.text_rgb & 0xFFFFFFu;
    int i = 0;
#if defined(__ARM_NEON)
    const uint8x16_t part16 = vdupq_n_u8((uint8_t)part);
    const uint8x16_t rest16 = vdupq_n_u8((uint8_t)(256 - part));   /* unused when part is 0 */
    const uint8x16_t strength16 = vdupq_n_u8((uint8_t)strength);   /* unused at 256 */
    const uint8x16_t full = vdupq_n_u8(255);
    const uint16x8_t half = vdupq_n_u16(128);
    uint8x16_t back_c[3], text_c[3];
    for (int c = 0; c < 3; c++) {
        back_c[c] = vdupq_n_u8((uint8_t)(back >> (c * 8)));
        text_c[c] = vdupq_n_u8((uint8_t)(text >> (c * 8)));
    }
    for (; i + 16 <= count; i += 16) {
        uint8x16_t cover = vld1q_u8(upper + i);
        if (part) {
            uint8x16_t under = vld1q_u8(lower + i);
            uint16x8_t low = vmlal_u8(vmull_u8(vget_low_u8(cover), vget_low_u8(rest16)),
                                      vget_low_u8(under), vget_low_u8(part16));
            uint16x8_t high = vmlal_u8(vmull_u8(vget_high_u8(cover), vget_high_u8(rest16)),
                                       vget_high_u8(under), vget_high_u8(part16));
            cover = vcombine_u8(vshrn_n_u16(low, 8), vshrn_n_u16(high, 8));
        }
        if (strength < 256) {
            cover = vcombine_u8(
                vshrn_n_u16(vmull_u8(vget_low_u8(cover), vget_low_u8(strength16)), 8),
                vshrn_n_u16(vmull_u8(vget_high_u8(cover), vget_high_u8(strength16)), 8));
        }
        uint8x16_t keep = vsubq_u8(full, cover);
        uint8x16x4_t out;
        for (int c = 0; c < 3; c++) {
            /* back * (255 - cover) + text * cover, over 255, to the nearest. */
            uint16x8_t low = vaddq_u16(
                vmlal_u8(vmull_u8(vget_low_u8(back_c[c]), vget_low_u8(keep)),
                         vget_low_u8(text_c[c]), vget_low_u8(cover)), half);
            uint16x8_t high = vaddq_u16(
                vmlal_u8(vmull_u8(vget_high_u8(back_c[c]), vget_high_u8(keep)),
                         vget_high_u8(text_c[c]), vget_high_u8(cover)), half);
            low = vsraq_n_u16(low, low, 8);
            high = vsraq_n_u16(high, high, 8);
            out.val[c] = vcombine_u8(vshrn_n_u16(low, 8), vshrn_n_u16(high, 8));
        }
        out.val[3] = vdupq_n_u8(0);
        /* Blue, green, red, nothing: a pixel's four bytes as they lie. */
        vst4q_u8((uint8_t *)(dst + i), out);
    }
#endif
    for (; i < count; i++) {
        uint32_t cover = upper[i];
        if (part) cover = (cover * (uint32_t)(256 - part) + lower[i] * (uint32_t)part) >> 8;
        if (strength < 256) cover = (cover * (uint32_t)strength) >> 8;
        uint32_t pixel = 0;
        for (int shift = 16; shift >= 0; shift -= 8) {
            uint32_t mixed = ((back >> shift) & 0xFFu) * (255u - cover) +
                             ((text >> shift) & 0xFFu) * cover + 128u;
            pixel = (pixel << 8) | ((mixed + (mixed >> 8)) >> 8);
        }
        dst[i] = pixel;
    }
}

/* The synopsis's area as it is at `scroll_ms`: the background, and the part
   of the text that is in the area now. Where text is cut at the top or the
   bottom it fades out over a line's height instead of ending on an edge.
   This is every frame of a scroll: rows of the mask, and no row that has
   nothing in it costs more than its background. */
static void jw__synopsis_paint(uint32_t *pixels, int w, int h, uint64_t scroll_ms) {
    if (!s_scroll.on || !s_synopsis.mask) return;
    int offset, shows;
    (void)jw__scroll_at(scroll_ms, &offset, &shows);
    int lines_up = offset >> 8, part = offset & 0xFF;
    /* The soft edges come and go with the text behind them, never at once. */
    int edge = s_scroll.edge > 0 ? s_scroll.edge : 1;
    int above = offset / 256, below = s_scroll.distance - (offset + 255) / 256;
    int top_soft = above >= edge ? 256 : above * 256 / edge;
    int bottom_soft = below >= edge ? 256 : below * 256 / edge;
    /* The part of the area that is in the picture. */
    int x0 = s_scroll.x < 0 ? -s_scroll.x : 0;
    int count = (s_scroll.x + s_scroll.w > w ? w - s_scroll.x : s_scroll.w) - x0;
    if (count <= 0) return;
    const uint8_t *empty = s_synopsis.mask + (size_t)s_synopsis.h * (size_t)s_synopsis.w;
    for (int row = 0; row < s_scroll.h; row++) {
        int py = s_scroll.y + row;
        if (py < 0 || py >= h) continue;
        int strength = shows;
        if (row < edge) strength = strength * (256 - top_soft * (edge - row) / edge) / 256;
        if (s_scroll.h - 1 - row < edge) {
            strength = strength * (256 - bottom_soft * (edge - (s_scroll.h - 1 - row)) / edge) / 256;
        }
        int from = row + lines_up;
        if (from > s_synopsis.h) from = s_synopsis.h;
        int next = from + 1 > s_synopsis.h ? s_synopsis.h : from + 1;
        uint32_t *dst = pixels + (size_t)py * (size_t)w + (size_t)(s_scroll.x + x0);
        /* On a backdrop a row's background is the row's own color. */
        uint32_t back = (s_scroll.back_rows ? s_scroll.back_rows[py] : s_scroll.back_rgb) & 0xFFFFFFu;
        if (strength <= 0 || (!s_synopsis.inked[from] && (!part || !s_synopsis.inked[next]))) {
            jw__synopsis_fill(dst, count, back);
            continue;
        }
        const uint8_t *upper = from < s_synopsis.h
            ? s_synopsis.mask + (size_t)from * (size_t)s_synopsis.w + (size_t)x0 : empty;
        const uint8_t *lower = next < s_synopsis.h
            ? s_synopsis.mask + (size_t)next * (size_t)s_synopsis.w + (size_t)x0 : empty;
        jw__synopsis_row(dst, upper, lower, count, part, strength, back);
    }
}

/* The size to draw `text` at so that it fits `max_w`: `px` where it does,
   else smaller, though never below `min_px`: what is still too wide there is
   for the caller to cut. Width follows size closely, so this opens a font or
   two and not every size on the way down. */
static int jw__px_to_fit(const char *text, int px, int min_px, bool bold, int max_w) {
    int w = jw__measure(jw_second_font(text, px, bold), text);
    if (w <= max_w) return px;
    int fit = px * max_w / w;
    while (fit > min_px && jw__measure(jw_second_font(text, fit, bold), text) > max_w) fit--;
    return fit > min_px ? fit : min_px;
}

/* A game: its art on the left with what a tap does under it, and beside it
   its name, its lines, its rating, its facts and what it is about. The
   left side is JW_SECOND_SCENE_ART_PERCENT of the width, which is where
   jawakad takes a tap as one on the art: the art, its shadow and the button
   all stay inside it. */
static void jw__draw_detail(jw_second_canvas *canvas, const jw_second_scene *scene,
                            const jw_metrics *metrics, uint64_t scroll_ms) {
    int side_w = canvas->w * JW_SECOND_SCENE_ART_PERCENT / 100;
    int box_x = metrics->margin;
    int box_w = side_w - metrics->shadow - box_x;
    int room_h = canvas->h - 2 * metrics->margin;
    uint32_t dim = jw_second_paint_mix(scene->colors.background, scene->colors.muted, 110);
    s_layout.detail = true;

    /* The button under the art. A translation can be much longer than the
       English, so its text gets smaller before it is cut; the button is as
       tall either way. */
    char action[JW_SECOND_SCENE_SHORT_MAX + 4];
    TTF_Font *action_font =
        scene->action[0] ? jw_second_font(scene->action, metrics->body_px, true) : NULL;
    int pill_w = 0, pill_h = 0, action_w = 0;
    if (action_font) {
        pill_h = TTF_FontHeight(action_font) + metrics->gap * 3 / 4;
        int px = jw__px_to_fit(scene->action, metrics->body_px, metrics->least_px, true,
                               box_w - pill_h);
        TTF_Font *smaller = jw_second_font(scene->action, px, true);
        if (smaller) action_font = smaller;
        action_w = jw_osd_fit_text(scene->action, box_w - pill_h, jw__measure, action_font,
                                   action, sizeof(action));
        /* Wide enough to look like something to press. */
        pill_w = action_w + pill_h * 3 / 2;
        if (pill_w < box_w * 3 / 5) pill_w = box_w * 3 / 5;
        if (pill_w > box_w) pill_w = box_w;
        if (action_w <= 0) pill_w = pill_h = 0;
    }
    int pill_gap = pill_h ? metrics->gap : 0;
    int box_h = room_h - pill_gap - pill_h;

    /* The art and its button are one group, in the middle of the height;
       the text has the right side from top to bottom, whatever the art's
       shape. */
    jw_second_art_place place;
    memset(&place, 0, sizeof(place));
    place.box_w = place.logo_w = box_w;
    place.box_h = place.logo_h = box_h;
    place.room_y = metrics->margin;
    place.room_h = room_h;
    place.below = pill_gap + pill_h;
    const jw_second_art *art = NULL;
    jw_second_art_state state = jw_second_art_get(scene->art, &place, &art);
    s_art_pending = state == JW_SECOND_ART_PENDING;

    /* The art, or the place of a cover of the usual shape. */
    int art_w, art_h;
    if (art) {
        art_w = art->w;
        art_h = art->h;
    } else {
        jw_second_art_fit(600, 800, box_w * 17 / 20, box_h, &art_w, &art_h);
    }
    int art_x = box_x + (box_w - art_w) / 2;
    int art_y = jw_second_art_top(&place, art_h);
    if (art) {
        jw__draw_art(canvas, scene, art, art_x, art_y, metrics);
    } else if (state == JW_SECOND_ART_NONE) {
        /* No art for this game: a quiet card where it would be. */
        jw_second_paint_round_rect(canvas, art_x, art_y, art_w, art_h, metrics->radius,
                                   scene->colors.muted, 30);
        int sign = art_w * 2 / 5;
        jw_second_paint_shape_kept(canvas, art_x + (art_w - sign) / 2, art_y + (art_h - sign) / 2,
                                   sign, jw__no_art_shape, 0,
                                   jw_second_paint_mix(scene->colors.background,
                                                       scene->colors.muted, 84), 0);
    }
    if (pill_h) {
        int pill_x = box_x + (box_w - pill_w) / 2, pill_y = art_y + art_h + pill_gap;
        jw_second_paint_shadow(canvas, pill_x, pill_y, pill_w, pill_h, pill_h / 2,
                               metrics->shadow / 2, jw__shadow_alpha(scene));
        jw_second_paint_round_rect(canvas, pill_x, pill_y, pill_w, pill_h, pill_h / 2,
                                   scene->colors.accent, 255);
        jw__text(canvas, action_font, action, pill_x + (pill_w - action_w) / 2,
                 pill_y + (pill_h - TTF_FontHeight(action_font)) / 2,
                 jw__ink_on(scene->colors.accent));
        s_layout.action_x = pill_x;
        s_layout.action_y = pill_y;
        s_layout.action_w = pill_w;
        s_layout.action_h = pill_h;
    }

    /* The right side: from the same top for every game, whatever its art's
       shape, down to the margin. A part that no longer fits is left out,
       never squeezed. */
    int col_x = side_w + metrics->gap / 2;
    int col_w = canvas->w - metrics->margin - col_x;
    int bottom = canvas->h - metrics->margin;
    int section = metrics->gap * 3 / 4;
    int col_y = metrics->margin + metrics->gap;
    int y = col_y;
    s_layout.text_x = col_x;
    s_layout.text_y = col_y;
    s_layout.text_w = col_w;

    char title[JW_DETAIL_TITLE_LINES][JW_OSD_SCREEN_LINE_MAX];
    TTF_Font *title_font = jw_second_font(scene->title, metrics->title_px, true);
    int title_n = title_font
        ? jw_osd_screen_wrap(scene->title, col_w, jw__measure, title_font, title,
                             JW_DETAIL_TITLE_LINES)
        : 0;
    if (title_n) {
        /* The capitals' tops at the column's top, not the line's own top,
           which is a little above them. */
        int capital = 0;
        if (TTF_GlyphMetrics(title_font, 'H', NULL, NULL, NULL, &capital, NULL) == 0 &&
            capital > 0 && capital < TTF_FontAscent(title_font)) {
            y -= TTF_FontAscent(title_font) - capital;
        }
        for (int i = 0; i < title_n && y + TTF_FontHeight(title_font) <= bottom; i++) {
            jw__text(canvas, title_font, title[i], col_x, y, scene->colors.text);
            y += TTF_FontLineSkip(title_font);
        }
        y += metrics->gap / 3;
    }

    bool lines_drawn = false;
    for (int i = 0; i < scene->line_count && i < JW_SECOND_SCENE_LINES; i++) {
        char line[JW_SECOND_SCENE_TEXT_MAX + 4];
        TTF_Font *font = jw_second_font(scene->lines[i], metrics->body_px, false);
        if (!font || y + TTF_FontHeight(font) > bottom ||
            jw_osd_fit_text(scene->lines[i], col_w, jw__measure, font, line, sizeof(line)) <= 0) {
            continue;
        }
        jw__text(canvas, font, line, col_x, y, scene->colors.muted);
        y += TTF_FontLineSkip(font);
        lines_drawn = true;
    }
    if (lines_drawn) y += section;

    /* The rating: five stars, the last one lit maybe half. */
    int star = metrics->body_px * 5 / 4;
    if (scene->rating > 0 && y + star <= bottom) {
        int rating = scene->rating > 10 ? 10 : scene->rating;
        /* An accent the background swallows is no color for a star. */
        uint32_t lit = jw_second_contrast(scene->colors.accent, scene->colors.background) >= 1.5
                           ? scene->colors.accent
                           : scene->colors.text;
        for (int i = 0; i < 5; i++) {
            int halves = rating - i * 2 >= 2 ? 2 : rating - i * 2 == 1 ? 1 : 0;
            jw_second_paint_shape_kept(canvas, col_x + i * (star + star / 6), y, star,
                                       jw__star_shape, halves, lit, dim);
        }
        y += star + section;
    }

    /* The facts: a small table, each one's label over its value, set
       closer than the font sets two lines so that six of them fit under a
       name and a line. */
    int hairline = metrics->gap / 20 < 1 ? 1 : metrics->gap / 20;
    int row_gap = metrics->gap / 2;
    int label_h = metrics->label_px * 6 / 5, value_h = metrics->body_px * 5 / 4;
    bool facts_drawn = false;
    for (int i = 0; i < scene->fact_count && i < JW_SECOND_SCENE_FACTS; i++) {
        const jw_second_fact *fact = &scene->facts[i];
        char label[JW_SECOND_SCENE_SHORT_MAX + 4], value[JW_SECOND_SCENE_TEXT_MAX + 4];
        TTF_Font *label_font = jw_second_font(fact->label, metrics->label_px, false);
        TTF_Font *value_font = jw_second_font(fact->value, metrics->body_px, false);
        int label_w = label_font
            ? jw_osd_fit_text(fact->label, col_w, jw__measure, label_font, label, sizeof(label))
            : 0;
        int value_w = value_font
            ? jw_osd_fit_text(fact->value, col_w, jw__measure, value_font, value, sizeof(value))
            : 0;
        if (label_w <= 0 && value_w <= 0) continue;
        int row_h = (label_w > 0 ? label_h : 0) + (value_w > 0 ? value_h : 0);
        int lead = facts_drawn ? row_gap : 0;
        if (y + lead + row_h > bottom) break;
        if (facts_drawn) {
            jw_second_paint_round_rect(canvas, col_x, y + (row_gap - hairline) / 2, col_w, hairline,
                                       0, scene->colors.muted, 70);
            y += row_gap;
        }
        /* Each in the middle of its line's height, whatever the font's own. */
        if (label_w > 0) {
            jw__text(canvas, label_font, label, col_x,
                     y + (label_h - TTF_FontHeight(label_font)) / 2, scene->colors.muted);
            y += label_h;
        }
        if (value_w > 0) {
            jw__text(canvas, value_font, value, col_x,
                     y + (value_h - TTF_FontHeight(value_font)) / 2, scene->colors.text);
            y += value_h;
        }
        facts_drawn = true;
    }
    if (facts_drawn) y += section;

    /* What the game is about, in the height that is left; when that isn't
       enough, it scrolls there. */
    TTF_Font *read_font =
        scene->synopsis[0] ? jw_second_font(scene->synopsis, metrics->read_px, false) : NULL;
    if (read_font && bottom - y >= metrics->read_px * 2 &&
        jw__synopsis_set(scene->synopsis, read_font, metrics->read_px, col_w)) {
        s_scroll.on = true;
        s_scroll.x = col_x;
        s_scroll.y = y;
        s_scroll.w = s_synopsis.w < canvas->w - col_x ? s_synopsis.w : canvas->w - col_x;
        s_scroll.h = s_synopsis.h < bottom - y ? s_synopsis.h : bottom - y;
        s_scroll.distance = s_synopsis.h - s_scroll.h;
        s_scroll.edge = metrics->read_px;
        s_scroll.move_ms = (int)(s_scroll.distance * 1000.0 /
                                 (JW_SCROLL_SPEED * jw__scale(canvas->w, canvas->h)));
        s_scroll.text_rgb = scene->colors.text;
        s_scroll.back_rgb = scene->colors.background;
        s_scroll.back_rows = s_layout.backdrop ? s_backdrop.rows : NULL;
        jw__synopsis_paint(canvas->pixels, canvas->w, canvas->h, scroll_ms);
        y += s_scroll.h;
        s_layout.scroll_x = s_scroll.x;
        s_layout.scroll_y = s_scroll.y;
        s_layout.scroll_w = s_scroll.w;
        s_layout.scroll_h = s_scroll.h;
        s_layout.scroll_distance = s_scroll.distance;
        s_layout.scroll_move_ms = s_scroll.move_ms;
    }
    /* As tall as what was drawn: the last gap isn't text. */
    s_layout.text_h = (y < bottom ? y : bottom) - col_y;
}

/* Something to read or to tap beside the art: the two-column view. A name
   and a line under an icon stay in the middle. */
static bool jw__has_detail(const jw_second_scene *scene) {
    return scene->rating > 0 || scene->synopsis[0] || scene->action[0] || scene->fact_count > 0;
}

static void jw__draw_game(jw_second_canvas *canvas, const jw_second_scene *scene,
                          const jw_metrics *metrics, uint64_t scroll_ms) {
    /* Two columns need the room for two: on a panel too narrow for them,
       the one in the middle. */
    int side_w = canvas->w * JW_SECOND_SCENE_ART_PERCENT / 100;
    bool room = side_w - metrics->shadow - metrics->margin >= metrics->body_px * 4 &&
                canvas->w - metrics->margin - side_w >= metrics->body_px * 8;
    if (jw__has_detail(scene) && room) jw__draw_detail(canvas, scene, metrics, scroll_ms);
    else jw__draw_centered(canvas, scene, metrics);
}

/* ── Status ─────────────────────────────────────────────────────────────── */

void jw_second_screen_clock_text(int clock, const struct tm *tm, char *time_text,
                                 size_t time_size, char *suffix, size_t suffix_size) {
    if (time_text && time_size) time_text[0] = '\0';
    if (suffix && suffix_size) suffix[0] = '\0';
    if (!tm || !time_text || !time_size || (clock != 12 && clock != 24)) return;
    if (clock == 24) {
        snprintf(time_text, time_size, "%02d:%02d", tm->tm_hour, tm->tm_min);
        return;
    }
    int hour = tm->tm_hour % 12;
    snprintf(time_text, time_size, "%d:%02d", hour ? hour : 12, tm->tm_min);
    if (suffix && suffix_size) snprintf(suffix, suffix_size, "%s", tm->tm_hour < 12 ? "AM" : "PM");
}

/* Cells of given widths laid left to right into rows no wider than max_w,
   each row centered. */
#define JW_FLOW_MAX 8
typedef struct {
    int count;
    int width[JW_FLOW_MAX];
    int row[JW_FLOW_MAX];
    int x[JW_FLOW_MAX];      /* from the picture's left edge */
    int rows;
} jw_flow;

static void jw__flow_layout(jw_flow *flow, int picture_w, int max_w, int cell_gap) {
    int row = 0, used = 0, first = 0;
    for (int i = 0; i <= flow->count; i++) {
        bool wraps = i < flow->count && used > 0 && used + cell_gap + flow->width[i] > max_w;
        if (i == flow->count || wraps) {
            /* Close the row: center what it holds. */
            int x = (picture_w - used) / 2;
            for (int j = first; j < i; j++) {
                flow->row[j] = row;
                flow->x[j] = x;
                x += flow->width[j] + cell_gap;
            }
            if (i == flow->count) break;
            row++;
            used = 0;
            first = i;
        }
        used += (used > 0 ? cell_gap : 0) + flow->width[i];
    }
    flow->rows = flow->count ? row + 1 : 0;
}

static void jw__draw_status(jw_second_canvas *canvas, const jw_second_scene *scene,
                            time_t now, const jw_metrics *metrics) {
    int max_w = canvas->w - 2 * metrics->margin;
    uint32_t dim = jw_second_paint_mix(scene->colors.background, scene->colors.muted, 110);

    /* The hints, along the bottom: a button in a pill, then what it does. */
    jw_flow hints = { 0 };
    char hint_labels[JW_SECOND_SCENE_HINTS][JW_SECOND_SCENE_SHORT_MAX + 4];
    TTF_Font *hint_fonts[JW_SECOND_SCENE_HINTS], *button_fonts[JW_SECOND_SCENE_HINTS];
    int pill_w[JW_SECOND_SCENE_HINTS], hint_of[JW_SECOND_SCENE_HINTS];
    TTF_Font *hint_ruler = jw_second_font("A", metrics->hint_px, false);
    TTF_Font *button_ruler = jw_second_font("A", metrics->button_px, true);
    int pill_h = (button_ruler ? TTF_FontHeight(button_ruler) : metrics->button_px) + metrics->gap / 4;
    int hint_row_h = hint_ruler ? TTF_FontLineSkip(hint_ruler) : metrics->hint_px;
    if (hint_row_h < pill_h) hint_row_h = pill_h;
    int pill_gap = metrics->gap / 3;
    for (int i = 0; i < scene->hint_count && i < JW_SECOND_SCENE_HINTS; i++) {
        const jw_second_hint *hint = &scene->hints[i];
        int n = hints.count;
        TTF_Font *label_font = jw_second_font(hint->label, metrics->hint_px, false);
        TTF_Font *button_font = jw_second_font(hint->button, metrics->button_px, true);
        int label_w = label_font
            ? jw_osd_fit_text(hint->label, max_w / 3, jw__measure, label_font,
                              hint_labels[n], sizeof(hint_labels[0]))
            : 0;
        int button_w = jw__measure(button_font, hint->button);
        if (label_w <= 0 && button_w <= 0) continue;
        pill_w[n] = button_w > 0 ? button_w + pill_h * 2 / 3 : 0;
        if (button_w > 0 && pill_w[n] < pill_h) pill_w[n] = pill_h;
        if (label_w <= 0) hint_labels[n][0] = '\0';
        hint_fonts[n] = label_font;
        button_fonts[n] = button_font;
        hint_of[n] = i;
        hints.width[n] = pill_w[n] + (pill_w[n] && label_w > 0 ? pill_gap : 0) +
                         (label_w > 0 ? label_w : 0);
        hints.count++;
    }
    int row_gap = metrics->gap / 2;
    jw__flow_layout(&hints, canvas->w, max_w, metrics->gap * 5 / 4);
    int hints_h = hints.rows ? hints.rows * hint_row_h + (hints.rows - 1) * row_gap : 0;
    int hints_top = canvas->h - metrics->margin - hints_h;
    for (int n = 0; n < hints.count; n++) {
        const jw_second_hint *hint = &scene->hints[hint_of[n]];
        int x = hints.x[n];
        int row_y = hints_top + hints.row[n] * (hint_row_h + row_gap);
        if (pill_w[n]) {
            int pill_y = row_y + (hint_row_h - pill_h) / 2;
            jw_second_paint_round_rect(canvas, x, pill_y, pill_w[n], pill_h, pill_h / 2,
                                       scene->colors.muted, 255);
            TTF_Font *font = button_fonts[n];
            jw__text(canvas, font, hint->button,
                     x + (pill_w[n] - jw__measure(font, hint->button)) / 2,
                     pill_y + (pill_h - TTF_FontHeight(font)) / 2, scene->colors.background);
            x += pill_w[n] + pill_gap;
        }
        if (hint_labels[n][0]) {
            jw__text(canvas, hint_fonts[n], hint_labels[n], x,
                     row_y + (hint_row_h - TTF_FontHeight(hint_fonts[n])) / 2,
                     scene->colors.text);
        }
    }

    /* The items: an icon and its text, in rows. */
    jw_flow items = { 0 };
    char item_texts[JW_SECOND_SCENE_ITEMS][JW_SECOND_SCENE_SHORT_MAX + 4];
    TTF_Font *item_fonts[JW_SECOND_SCENE_ITEMS];
    int item_of[JW_SECOND_SCENE_ITEMS];
    TTF_Font *body_ruler = jw_second_font("A", metrics->body_px, false);
    int item_row_h = body_ruler ? TTF_FontLineSkip(body_ruler) : metrics->body_px;
    if (item_row_h < metrics->icon) item_row_h = metrics->icon;
    int icon_gap = metrics->gap * 2 / 5;
    for (int i = 0; i < scene->item_count && i < JW_SECOND_SCENE_ITEMS; i++) {
        const jw_second_item *item = &scene->items[i];
        int n = items.count;
        bool has_icon = item->icon != JW_SECOND_ICON_NONE;
        TTF_Font *font = jw_second_font(item->text, metrics->body_px, false);
        int text_w = font
            ? jw_osd_fit_text(item->text, max_w * 2 / 5, jw__measure, font,
                              item_texts[n], sizeof(item_texts[0]))
            : 0;
        if (text_w <= 0) item_texts[n][0] = '\0';
        if (!has_icon && text_w <= 0) continue;
        item_fonts[n] = font;
        item_of[n] = i;
        items.width[n] = (has_icon ? metrics->icon : 0) + (has_icon && text_w > 0 ? icon_gap : 0) +
                         (text_w > 0 ? text_w : 0);
        items.count++;
    }
    jw__flow_layout(&items, canvas->w, max_w, metrics->gap * 3 / 2);
    int items_h = items.rows ? items.rows * item_row_h + (items.rows - 1) * row_gap : 0;

    /* The clock, the items under it, and a short bar in the theme's accent
       between the two: one block in the middle of what the hints leave. */
    char time_text[16], suffix[8];
    struct tm tm;
    time_t at = now;
    localtime_r(&at, &tm);
    jw_second_screen_clock_text(scene->clock, &tm, time_text, sizeof(time_text),
                                suffix, sizeof(suffix));
    if (!scene->clock_suffix) {
        suffix[0] = '\0';   /* the status bar's clock without AM or PM */
    }
    TTF_Font *clock_font = time_text[0] ? jw_second_font(time_text, metrics->clock_px, true) : NULL;
    TTF_Font *suffix_font = suffix[0] ? jw_second_font(suffix, metrics->title_px, true) : NULL;
    int clock_h = clock_font ? TTF_FontHeight(clock_font) : 0;
    int bar_h = metrics->gap / 4 < 3 ? 3 : metrics->gap / 4;
    int bar_block = clock_h && items_h ? bar_h + metrics->gap : 0;
    int block_h = clock_h + bar_block + items_h;
    int top = metrics->margin;
    int bottom = hints_h ? hints_top - metrics->gap : canvas->h - metrics->margin;
    int y = top + (bottom - top - block_h) / 2;
    if (y < top) y = top;

    if (clock_font) {
        int time_w = jw__measure(clock_font, time_text);
        int suffix_gap = metrics->gap / 2;
        int suffix_w = suffix_font ? jw__measure(suffix_font, suffix) : 0;
        int x = (canvas->w - time_w - (suffix_w ? suffix_gap + suffix_w : 0)) / 2;
        jw__text(canvas, clock_font, time_text, x, y, scene->colors.text);
        if (suffix_w) {
            /* AM or PM stands on the digits' baseline. */
            jw__text(canvas, suffix_font, suffix, x + time_w + suffix_gap,
                     y + TTF_FontAscent(clock_font) - TTF_FontAscent(suffix_font),
                     scene->colors.muted);
        }
        y += clock_h;
    }
    if (bar_block) {
        int bar_w = metrics->gap * 3;
        jw_second_paint_round_rect(canvas, (canvas->w - bar_w) / 2, y, bar_w, bar_h,
                                   bar_h / 2, scene->colors.accent, 255);
        y += bar_block;
    }
    for (int n = 0; n < items.count; n++) {
        const jw_second_item *item = &scene->items[item_of[n]];
        int x = items.x[n];
        int row_y = y + items.row[n] * (item_row_h + row_gap);
        if (item->icon != JW_SECOND_ICON_NONE) {
            jw_second_icon_draw(canvas, item->icon, item->level, x,
                                row_y + (item_row_h - metrics->icon) / 2, metrics->icon,
                                scene->colors.text, dim);
            x += metrics->icon + icon_gap;
        }
        if (item_texts[n][0]) {
            jw__text(canvas, item_fonts[n], item_texts[n], x,
                     row_y + (item_row_h - TTF_FontHeight(item_fonts[n])) / 2,
                     scene->colors.text);
        }
    }
}

/* ── A picture ──────────────────────────────────────────────────────────── */

int jw_second_screen_render(const jw_second_scene *scene, time_t now,
                            uint32_t *picture, int w, int h) {
    return jw_second_screen_render_at(scene, now, 0, picture, w, h);
}

int jw_second_screen_render_at(const jw_second_scene *scene, time_t now, uint64_t scroll_ms,
                               uint32_t *picture, int w, int h) {
    if (!picture || w <= 0 || h <= 0) return -1;
    jw_second_canvas canvas = { picture, w, h };
    s_art_pending = false;
    memset(&s_layout, 0, sizeof(s_layout));
    memset(&s_scroll, 0, sizeof(s_scroll));
    if (!scene || scene->view == JW_SECOND_VIEW_DARK) {
        jw_second_paint_fill(&canvas, 0x000000u);
        return 0;
    }
    jw_second_paint_fill(&canvas, scene->colors.background);
    jw_second_fonts_begin();
    if (!jw_second_fonts_ready()) return -1;

    jw_metrics metrics;
    jw__metrics_for(w, h, &metrics);
    jw__draw_backdrop(&canvas, scene);
    if (scene->view == JW_SECOND_VIEW_GAME) {
        jw__draw_game(&canvas, scene, &metrics, scroll_ms);
    } else {
        jw__draw_status(&canvas, scene, now, &metrics);
    }
    return 0;
}

bool jw_second_screen_render_art_pending(void) {
    return s_art_pending;
}

const jw_second_screen_layout *jw_second_screen_render_layout(void) {
    return &s_layout;
}

int jw_second_screen_scroll_wait(uint64_t scroll_ms) {
    int offset, shows;
    return jw__scroll_at(scroll_ms, &offset, &shows);
}

bool jw_second_screen_render_scroll(uint64_t scroll_ms, uint32_t *picture, int w, int h,
                                    jw_second_screen_area *area) {
    if (!picture || !s_scroll.on || s_scroll.distance <= 0) return false;
    jw__synopsis_paint(picture, w, h, scroll_ms);
    if (area) {
        area->x = s_scroll.x;
        area->y = s_scroll.y;
        area->w = s_scroll.w;
        area->h = s_scroll.h;
    }
    return true;
}

void jw_second_screen_render_shutdown(void) {
    jw_second_art_shutdown();
    jw_second_fonts_shutdown();
    jw_second_paint_shutdown();
    jw__backdrop_drop();
    free(s_synopsis.mask);
    free(s_synopsis.inked);
    memset(&s_synopsis, 0, sizeof(s_synopsis));
    memset(&s_scroll, 0, sizeof(s_scroll));
    s_art_pending = false;
}
