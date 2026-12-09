/* The second screen's views; see render.h. */
#include "cmd/jawaka-second-screen/render.h"

#include "cmd/jawaka-osd/osd_layout.h"
#include "cmd/jawaka-osd/osd_screen.h"
#include "cmd/jawaka-second-screen/art.h"
#include "cmd/jawaka-second-screen/fonts.h"
#include "cmd/jawaka-second-screen/icons.h"
#include "cmd/jawaka-second-screen/paint.h"

#include <SDL.h>
#include <SDL_ttf.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define JW_TITLE_LINES 2

/* Sizes for one picture. The launcher's text is 2 * (12 + CAT_FONT_BUMP)
   pixels on a 1024-wide panel, and everything here follows from that and
   from how the picture compares with 1024x768. */
typedef struct {
    int margin;        /* from every edge */
    int gap;           /* between blocks */
    int body_px;       /* the game's lines, the status items */
    int title_px;      /* the game's name; the clock's AM or PM */
    int clock_px;
    int hint_px;       /* the hints' labels */
    int button_px;     /* the hints' buttons */
    int icon;          /* a status icon's box */
    int radius;        /* the art's corners */
} jw_metrics;

static bool s_art_pending;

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
    metrics->title_px = jw__scaled(scale, base * 1.5);
    metrics->clock_px = jw__scaled(scale, base * 5.0);
    metrics->hint_px = jw__scaled(scale, base * 0.9);
    metrics->button_px = jw__scaled(scale, base * 0.75);
    metrics->icon = jw__scaled(scale, base * 1.4);
    metrics->radius = jw__scaled(scale, 14);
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

static void jw__draw_game(jw_second_canvas *canvas, const jw_second_scene *scene,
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

    /* The art, in what is left above the text. Too little left (a huge font
       on a small panel) and the text has the picture to itself. */
    int box_h = canvas->h - 2 * metrics->margin - (text_h ? text_h + metrics->gap : 0);
    const jw_second_art *art = NULL;
    jw_second_art_state state = JW_SECOND_ART_NONE;
    if (box_h >= canvas->h / 5) {
        state = jw_second_art_get(scene->art, max_w, box_h, &art);
    }
    s_art_pending = state == JW_SECOND_ART_PENDING;

    int y;
    if (state == JW_SECOND_ART_NONE) {
        y = (canvas->h - text_h) / 2;
    } else {
        /* The text keeps its place whether the art has arrived or not. */
        y = canvas->h - metrics->margin - text_h;
        if (art) {
            jw_second_paint_image(canvas, art->rgba, art->w, art->h,
                                  (canvas->w - art->w) / 2,
                                  metrics->margin + (box_h - art->h) / 2, metrics->radius);
        }
    }
    for (int i = 0; i < title_n; i++, y += title_skip) {
        jw__text_centered(canvas, title_font, title[i], y, scene->colors.text);
    }
    y += between;
    for (int i = 0; i < line_n; i++) {
        jw__text_centered(canvas, line_fonts[i], lines[i], y, scene->colors.muted);
        y += TTF_FontLineSkip(line_fonts[i]);
    }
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
    if (!picture || w <= 0 || h <= 0) return -1;
    jw_second_canvas canvas = { picture, w, h };
    s_art_pending = false;
    if (!scene || scene->view == JW_SECOND_VIEW_DARK) {
        jw_second_paint_fill(&canvas, 0x000000u);
        return 0;
    }
    jw_second_paint_fill(&canvas, scene->colors.background);
    jw_second_fonts_begin();
    if (!jw_second_fonts_ready()) return -1;

    jw_metrics metrics;
    jw__metrics_for(w, h, &metrics);
    if (scene->view == JW_SECOND_VIEW_GAME) {
        jw__draw_game(&canvas, scene, &metrics);
    } else {
        jw__draw_status(&canvas, scene, now, &metrics);
    }
    return 0;
}

bool jw_second_screen_render_art_pending(void) {
    return s_art_pending;
}

void jw_second_screen_render_shutdown(void) {
    jw_second_art_shutdown();
    jw_second_fonts_shutdown();
    s_art_pending = false;
}
