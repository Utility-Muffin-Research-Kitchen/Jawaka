/* Rendering for `jawaka-osd --screen` (osd_screen.h), with SDL_ttf: apart
   from the program so the host tests draw every screen with the real font. */
#include "cmd/jawaka-osd/osd_layout.h"
#include "cmd/jawaka-osd/osd_screen.h"
#include "cmd/jawaka-osd/osd_text.h"

#include "internal/core/log.h"
#include "internal/i18n/i18n.h"

#include <SDL.h>
#include <SDL_ttf.h>
#include <limits.h>
#include <stdlib.h>

#define JW_SCREEN_BACKGROUND 0x000000u   /* as stock's screens, and the panel off */
#define JW_SCREEN_TITLE_LINES 2
#define JW_SCREEN_BODY_LINES  4

static int jw__measure(void *ctx, const char *text) {
    int w = 0, h = 0;
    if (!text || !text[0] || TTF_SizeUTF8((TTF_Font *)ctx, text, &w, &h) != 0) return 0;
    return w;
}

/* One line, centred, over the opaque picture. */
static void jw__draw_line(uint32_t *picture, int w, int h, TTF_Font *font,
                          const char *text, uint32_t rgb, int y) {
    if (!text || !text[0]) return;
    SDL_Color color = { 255, 255, 255, 255 };
    SDL_Surface *rendered = TTF_RenderUTF8_Blended(font, text, color);
    if (!rendered) return;
    SDL_Surface *s = SDL_ConvertSurfaceFormat(rendered, SDL_PIXELFORMAT_ARGB8888, 0);
    SDL_FreeSurface(rendered);
    if (!s) return;
    if (SDL_LockSurface(s) == 0) {
        int x0 = (w - s->w) / 2;
        for (int row = 0; row < s->h; row++) {
            int py = y + row;
            if (py < 0 || py >= h) continue;
            const uint8_t *line = (const uint8_t *)s->pixels + row * s->pitch;
            for (int col = 0; col < s->w; col++) {
                int px = x0 + col;
                if (px < 0 || px >= w) continue;
                uint32_t a = line[col * 4 + 3];
                if (!a) continue;
                uint32_t *dst = &picture[(size_t)py * (size_t)w + (size_t)px];
                uint32_t out = 0;
                for (int shift = 0; shift <= 16; shift += 8) {
                    uint32_t fg = (rgb >> shift) & 0xFFu, bg = (*dst >> shift) & 0xFFu;
                    out |= ((fg * a + bg * (255u - a) + 127u) / 255u) << shift;
                }
                *dst = out;
            }
        }
        SDL_UnlockSurface(s);
    }
    SDL_FreeSurface(s);
}

int jw_osd_screen_render(const jw_osd_screen *screen, uint32_t *picture, int w, int h) {
    if (!screen || !picture || w <= 0 || h <= 0) return -1;
    for (size_t i = 0; i < (size_t)w * (size_t)h; i++) picture[i] = JW_SCREEN_BACKGROUND;

    char path[PATH_MAX];
    if ((!TTF_WasInit() && TTF_Init() != 0) || !jw_osd_text_font_path(path, sizeof(path))) {
        jw_log_error("screen: no font; the screen stays blank");
        return -1;
    }
    jw_osd_banner_metrics metrics;
    jw_osd_banner_metrics_for(w, jw_osd_font_bump(getenv("CAT_FONT_BUMP")), &metrics);
    TTF_Font *title_font = TTF_OpenFont(path, metrics.font_px * 3 / 2);
    TTF_Font *body_font = TTF_OpenFont(path, metrics.font_px);
    if (!title_font || !body_font) {
        jw_log_error("screen: could not open %s: %s", path, TTF_GetError());
        if (title_font) TTF_CloseFont(title_font);
        if (body_font) TTF_CloseFont(body_font);
        return -1;
    }
    TTF_SetFontStyle(title_font, TTF_STYLE_BOLD);

    int max_w = w * 4 / 5;
    char title[JW_SCREEN_TITLE_LINES][JW_OSD_SCREEN_LINE_MAX];
    char body[JW_SCREEN_BODY_LINES][JW_OSD_SCREEN_LINE_MAX];
    int title_n = jw_osd_screen_wrap(T(screen->title), max_w, jw__measure, title_font,
                                     title, JW_SCREEN_TITLE_LINES);
    int body_n = screen->body
        ? jw_osd_screen_wrap(T(screen->body), max_w, jw__measure, body_font,
                             body, JW_SCREEN_BODY_LINES)
        : 0;
    int title_skip = TTF_FontLineSkip(title_font);
    int body_skip = TTF_FontLineSkip(body_font);
    int gap = body_n ? title_skip / 2 : 0;
    int y = (h - (title_n * title_skip + gap + body_n * body_skip)) / 2;
    for (int i = 0; i < title_n; i++, y += title_skip) {
        jw__draw_line(picture, w, h, title_font, title[i], JW_OSD_BANNER_TEXT, y);
    }
    y += gap;
    for (int i = 0; i < body_n; i++, y += body_skip) {
        jw__draw_line(picture, w, h, body_font, body[i], JW_OSD_BANNER_MUTED, y);
    }
    TTF_CloseFont(title_font);
    TTF_CloseFont(body_font);
    return 0;
}
